-- a statement prepared with the extended protocol stays usable
-- after the client moves to other backends

select $1::int as v \parse switch_pstmt

\bind_named switch_pstmt 1
\g

-- move to another backend by dropping pooled server connections
select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server"
\! sleep 1
select pg_backend_pid() <> :old_pid as switched;

\bind_named switch_pstmt 2
\g

select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server"
\! sleep 1
select pg_backend_pid() <> :old_pid as switched;

\bind_named switch_pstmt 3
\g
