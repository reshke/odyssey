-- a prepared ROLLBACK created in a failed transaction survives a backend switch
DROP TABLE IF EXISTS rollback_error_tx_switch;
CREATE TABLE rollback_error_tx_switch (i integer PRIMARY KEY);
INSERT INTO rollback_error_tx_switch VALUES (1);

BEGIN;
SELECT pg_backend_pid() AS old_pid \gset
INSERT INTO rollback_error_tx_switch VALUES (1);
ROLLBACK \parse rollback_error_tx_stmt
\bind_named rollback_error_tx_stmt
\g

-- Force a backend switch by terminating the current server connection
-- directly through PostgreSQL, as in the other prepared-statement tests.
\setenv OLD_PID :old_pid
\! psql "host=localhost port=5432 user=postgres dbname=postgres" -Atqc "select pg_terminate_backend($OLD_PID, 10000)"

BEGIN READ ONLY;
SELECT pg_backend_pid() <> :old_pid AS switched,
       current_setting('transaction_read_only') AS read_only;
\bind_named rollback_error_tx_stmt
\g

BEGIN;
UPDATE rollback_error_tx_switch SET i = 2 WHERE i = 1;
COMMIT;
SELECT i FROM rollback_error_tx_switch;
DROP TABLE rollback_error_tx_switch;
