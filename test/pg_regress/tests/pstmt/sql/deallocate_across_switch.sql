-- SQL DEALLOCATE of a statement prepared with the extended protocol

select 1 as v \parse dealloc_pstmt
deallocate dealloc_pstmt;

-- move to another backend and wait for the dropped connection to close
select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server with (wait)"
select pg_backend_pid() <> :old_pid as switched;

\bind_named dealloc_pstmt
\g

select 1 as v \parse dealloc_all_1
select 2 as v \parse dealloc_all_2
deallocate all;

select pg_backend_pid() as old_pid \gset
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server with (wait)"
select pg_backend_pid() <> :old_pid as switched;

\bind_named dealloc_all_1
\g
\bind_named dealloc_all_2
\g
