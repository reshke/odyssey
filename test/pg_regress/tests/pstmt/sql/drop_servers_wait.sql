-- Keep a backend busy while DROP SERVERS WITH (WAIT) runs.
\! (PGAPPNAME=drop_servers_wait_test psql -X -q "host=localhost port=6432 user=tuser dbname=postgres" -c "select pg_sleep(3)" >/dev/null 2>&1) &
\! for i in $(seq 1 50); do active=$(psql -X -qAt "host=localhost port=5432 user=postgres dbname=postgres" -c "select count(*) from pg_stat_activity where application_name = 'drop_servers_wait_test' and state = 'active'"); if [ "$active" = 1 ]; then echo t; exit 0; fi; sleep 0.1; done; echo f
\! psql -X -qAt "host=localhost port=6432 user=postgres dbname=console" -c "drop servers postgres_server with (wait)"
\! psql -X -qAt "host=localhost port=5432 user=postgres dbname=postgres" -c "select count(*) from pg_stat_activity where application_name = 'drop_servers_wait_test' and state = 'active'"
