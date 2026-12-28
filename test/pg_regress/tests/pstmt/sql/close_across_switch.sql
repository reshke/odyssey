-- a closed statement stays closed on other backends,
-- and its name can be prepared again

select 1 as v \parse close_pstmt
\close_prepared close_pstmt

-- move to another backend and wait for the dropped connection to close
select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server with (wait)"
select pg_backend_pid() <> :old_pid as switched;

\bind_named close_pstmt
\g

select 2 as v \parse close_pstmt

select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server with (wait)"
select pg_backend_pid() <> :old_pid as switched;

\bind_named close_pstmt
\g
