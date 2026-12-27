package main

import (
	"fmt"
	"net"
	"time"

	"github.com/jackc/pgx/v5/pgproto3"
)

type xprotoClient struct {
	conn     net.Conn
	frontend *pgproto3.Frontend
}

func openXprotoClient() (*xprotoClient, error) {
	conn, err := net.DialTimeout("tcp", "127.0.0.1:6432", 5*time.Second)
	if err != nil {
		return nil, err
	}

	client := &xprotoClient{
		conn:     conn,
		frontend: pgproto3.NewFrontend(conn, conn),
	}
	responses, err := client.exchange(&pgproto3.StartupMessage{
		ProtocolVersion: 196608,
		Parameters: map[string]string{
			"user":     "user1",
			"database": "db1",
		},
	})
	if err != nil {
		_ = conn.Close()
		return nil, err
	}
	if err := checkXprotoSuccess("startup", responses, 'I'); err != nil {
		_ = conn.Close()
		return nil, err
	}
	return client, nil
}

func (c *xprotoClient) close() {
	if c.conn == nil {
		return
	}
	c.frontend.Send(&pgproto3.Terminate{})
	_ = c.frontend.Flush()
	_ = c.conn.Close()
	c.conn = nil
}

func (c *xprotoClient) exchange(requests ...pgproto3.FrontendMessage) ([]pgproto3.BackendMessage, error) {
	if err := c.conn.SetDeadline(time.Now().Add(30 * time.Second)); err != nil {
		return nil, err
	}
	for _, request := range requests {
		c.frontend.Send(request)
	}
	if err := c.frontend.Flush(); err != nil {
		return nil, err
	}

	var responses []pgproto3.BackendMessage
	for {
		response, err := c.frontend.Receive()
		if err != nil {
			return nil, err
		}
		responses = append(responses, response)
		if _, ok := response.(*pgproto3.ReadyForQuery); ok {
			return responses, nil
		}
	}
}

func checkXprotoSuccess(label string, responses []pgproto3.BackendMessage, txStatus byte) error {
	for _, response := range responses {
		if pgErr, ok := response.(*pgproto3.ErrorResponse); ok {
			return fmt.Errorf("%s returned SQLSTATE %s: %s", label, pgErr.Code, pgErr.Message)
		}
		if ready, ok := response.(*pgproto3.ReadyForQuery); ok && ready.TxStatus != txStatus {
			return fmt.Errorf("%s returned transaction status %q, want %q", label, ready.TxStatus, txStatus)
		}
	}
	return nil
}

func checkXprotoError(label, code string, responses []pgproto3.BackendMessage) error {
	for _, response := range responses {
		if pgErr, ok := response.(*pgproto3.ErrorResponse); ok {
			if pgErr.Code != code {
				return fmt.Errorf("%s returned SQLSTATE %s (%s), want %s", label, pgErr.Code, pgErr.Message, code)
			}
			return checkXprotoReadyStatus(label, responses, 'E')
		}
	}
	return fmt.Errorf("%s returned no SQLSTATE %s error", label, code)
}

func checkXprotoReadyStatus(label string, responses []pgproto3.BackendMessage, txStatus byte) error {
	for _, response := range responses {
		if ready, ok := response.(*pgproto3.ReadyForQuery); ok {
			if ready.TxStatus != txStatus {
				return fmt.Errorf("%s returned transaction status %q, want %q", label, ready.TxStatus, txStatus)
			}
			return nil
		}
	}
	return fmt.Errorf("%s returned no ReadyForQuery", label)
}

// Reproduce prepared-statement name handling around deferred BEGIN and failed transactions.
func runDeferredBeginPstmtE2E() error {
	client, err := openXprotoClient()
	if err != nil {
		return fmt.Errorf("connect xproto client: %w", err)
	}
	defer client.close()

	responses, err := client.exchange(&pgproto3.Query{
		String: "DROP TABLE IF EXISTS sh1.odyssey_deferred_begin; " +
			"CREATE TABLE sh1.odyssey_deferred_begin (id integer PRIMARY KEY)",
	})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("create test table", responses, 'I'); err != nil {
		return err
	}

	responses, err = client.exchange(
		&pgproto3.Parse{
			Name:          "S_86",
			Query:         "COMMIT",
		},
		&pgproto3.Parse{
			Name:          "S_87",
			Query:         "UPDATE sh1.odyssey_deferred_begin SET id = $1 WHERE id = 100",
			ParameterOIDs: []uint32{23},
		},
		&pgproto3.Parse{
			Name:          "S_88",
			Query:         "INSERT INTO sh1.odyssey_deferred_begin VALUES ($1)",
			ParameterOIDs: []uint32{23},
		},
		&pgproto3.Sync{},
	)
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("prepare S_86, S_87 and S_88", responses, 'I'); err != nil {
		return err
	}

	if err := client.simpleQuery("BEGIN READ ONLY", 'T'); err != nil {
		return err
	}
	responses, err = client.exchange(bindUpdate("99"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoError("write in read-only transaction", "25006", responses); err != nil {
		return err
	}
	responses, err = client.exchange(bindCommit("S_86"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("execute S_86 commit in failed transaction", responses, 'I'); err != nil {
		return err
	}
	if !xprotoHasCommandTag(responses, "ROLLBACK") {
		return fmt.Errorf("S_86 did not roll back the failed read-only transaction")
	}

	responses, err = client.exchange(bindUpdate("99"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("reuse S_87 after read-only rollback", responses, 'I'); err != nil {
		return err
	}

	responses, err = client.exchange(bindInsert("1"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("insert before unique violation", responses, 'I'); err != nil {
		return err
	}

	if err := client.simpleQuery("BEGIN", 'T'); err != nil {
		return err
	}
	responses, err = client.exchange(bindInsert("1"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoError("duplicate key in explicit transaction", "23505", responses); err != nil {
		return err
	}
	responses, err = client.exchange(
		&pgproto3.Close{Name: "S_88", ObjectType: 'S'},
		&pgproto3.Sync{},
	)
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("close S_88 in failed transaction", responses, 'E'); err != nil {
		return err
	}
	if !xprotoHasCloseComplete(responses) {
		return fmt.Errorf("closing S_88 in failed transaction returned no CloseComplete")
	}
	if err := client.simpleQuery("ROLLBACK", 'I'); err != nil {
		return err
	}
	responses, err = client.exchange(
		&pgproto3.Parse{
			Name:          "S_88",
			Query:         "INSERT INTO sh1.odyssey_deferred_begin VALUES ($1)",
			ParameterOIDs: []uint32{23},
		},
		&pgproto3.Sync{},
	)
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("re-prepare S_88 after failed transaction", responses, 'I'); err != nil {
		return err
	}
	responses, err = client.exchange(bindInsert("2"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("reuse S_88 after unique violation rollback", responses, 'I'); err != nil {
		return err
	}

	client.close()
	client2, err := openXprotoClient()
	if err != nil {
		return fmt.Errorf("connect second xproto client: %w", err)
	}
	defer client2.close()

	responses, err = client2.exchange(
		&pgproto3.Parse{
			Name:          "S_86",
			Query:         "SELECT $1::integer",
			ParameterOIDs: []uint32{23},
		},
		&pgproto3.Parse{
			Name:          "S_87",
			Query:         "COMMIT",
		},
		&pgproto3.Sync{},
	)
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("second client prepare S_86 and S_87", responses, 'I'); err != nil {
		return err
	}
	if err := client2.simpleQuery("BEGIN READ ONLY", 'T'); err != nil {
		return err
	}
	responses, err = client2.exchange(bindSelect("S_86", "86"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("execute second client's S_86 SELECT", responses, 'T'); err != nil {
		return err
	}
	if !xprotoHasRow(responses, "86") {
		return fmt.Errorf("second client's S_86 returned no row 86")
	}
	responses, err = client2.exchange(bindCommit("S_87"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("execute second client's prepared S_87 commit", responses, 'I'); err != nil {
		return err
	}
	responses, err = client2.exchange(bindSelect("S_86", "87"), &pgproto3.Execute{}, &pgproto3.Sync{})
	if err != nil {
		return err
	}
	if err := checkXprotoSuccess("reuse second client's S_86 after commit", responses, 'I'); err != nil {
		return err
	}
	if !xprotoHasRow(responses, "87") {
		return fmt.Errorf("second client's S_86 returned no row 87 after commit")
	}

	return nil
}

func (c *xprotoClient) simpleQuery(query string, txStatus byte) error {
	responses, err := c.exchange(&pgproto3.Query{String: query})
	if err != nil {
		return err
	}
	return checkXprotoSuccess(query, responses, txStatus)
}

func bindInsert(value string) *pgproto3.Bind {
	return &pgproto3.Bind{
		PreparedStatement:    "S_88",
		ParameterFormatCodes: []int16{0},
		Parameters:           [][]byte{[]byte(value)},
	}
}

func bindUpdate(value string) *pgproto3.Bind {
	return &pgproto3.Bind{
		PreparedStatement:    "S_87",
		ParameterFormatCodes: []int16{0},
		Parameters:           [][]byte{[]byte(value)},
	}
}

func bindSelect(name, value string) *pgproto3.Bind {
	return &pgproto3.Bind{
		PreparedStatement:    name,
		ParameterFormatCodes: []int16{0},
		Parameters:           [][]byte{[]byte(value)},
		ResultFormatCodes:    []int16{0},
	}
}

func bindCommit(name string) *pgproto3.Bind {
	return &pgproto3.Bind{PreparedStatement: name}
}

func xprotoHasRow(responses []pgproto3.BackendMessage, value string) bool {
	for _, response := range responses {
		row, ok := response.(*pgproto3.DataRow)
		if ok && len(row.Values) == 1 && string(row.Values[0]) == value {
			return true
		}
	}
	return false
}

func xprotoHasCommandTag(responses []pgproto3.BackendMessage, tag string) bool {
	for _, response := range responses {
		command, ok := response.(*pgproto3.CommandComplete)
		if ok && string(command.CommandTag) == tag {
			return true
		}
	}
	return false
}

func xprotoHasCloseComplete(responses []pgproto3.BackendMessage) bool {
	for _, response := range responses {
		if _, ok := response.(*pgproto3.CloseComplete); ok {
			return true
		}
	}
	return false
}
