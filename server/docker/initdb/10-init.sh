#!/usr/bin/env bash
# Первичная настройка кластера. Официальный механизм postgres-образа: скрипты
# из /docker-entrypoint-initdb.d выполняются один раз, когда volume pgdata пуст.
#
# Готовит только сервер (роль, SSL, доступ), но не базы отделений — их создает
# `db.sh add`.
set -euo pipefail

: "${PB_DB_USER:?PB_DB_USER не задан}"
: "${PB_DB_PASS:?PB_DB_PASS не задан}"

[ "$PB_DB_USER" != "postgres" ] || {
    echo "PatientBase: PB_DB_USER=postgres использовать нельзя." >&2
    exit 1
}

# 1. Роль клиента.
psql -v ON_ERROR_STOP=1 --username "$POSTGRES_USER" --dbname postgres \
    -v pb_user="$PB_DB_USER" -v pb_pass="$PB_DB_PASS" <<'SQL'
SET password_encryption = 'scram-sha-256';
SELECT CASE
         WHEN EXISTS (SELECT 1 FROM pg_roles WHERE rolname = :'pb_user')
           THEN format('ALTER ROLE %I LOGIN PASSWORD %L', :'pb_user', :'pb_pass')
         ELSE format('CREATE ROLE %I LOGIN PASSWORD %L', :'pb_user', :'pb_pass')
       END
\gexec
SQL

# 2. Доступ: только SSL + пароль с любого адреса, внутри контейнера — trust.
cat >"${PGDATA}/pg_hba.conf" <<'EOF'
# PatientBase: только SSL + scram-sha-256
local   all   all                       trust
hostssl all   all   0.0.0.0/0           scram-sha-256
hostssl all   all   ::/0                scram-sha-256
EOF
chmod 0600 "${PGDATA}/pg_hba.conf"

# 3. Самоподписанный сертификат: рабочий сервер стартует уже с ssl=on.
openssl req -x509 -nodes -newkey rsa:2048 -days 3650 -subj "/CN=patientbase" \
    -keyout "${PGDATA}/server.key" -out "${PGDATA}/server.crt" >/dev/null 2>&1
chmod 0600 "${PGDATA}/server.key"

# 4. Настройки сервера — в postgresql.conf, чтобы пережить перезапуски.
cat >>"${PGDATA}/postgresql.conf" <<EOF

# PatientBase
listen_addresses = '*'
ssl = on
ssl_cert_file = '${PGDATA}/server.crt'
ssl_key_file = '${PGDATA}/server.key'
password_encryption = 'scram-sha-256'
log_connections = on
log_disconnections = on
EOF

# 5. Маркер для healthcheck: отличает временный сервер initdb от рабочего.
touch "${PGDATA}/.patientbase-init-done"
