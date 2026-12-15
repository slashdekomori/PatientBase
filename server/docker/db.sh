#!/usr/bin/env bash
# Все операции с базами PatientBase, кроме первого запуска (его делает setup.sh).
#
#   ./db.sh add travma                  база отделения со схемой
#   ./db.sh add hirurgia --from travma  копия базы
#   ./db.sh list                        список баз
#   ./db.sh check [имя]                 проверки сервера и схемы
#   ./db.sh backup                      дамп всех баз в ./backups
#   ./db.sh restore travma file.dump    восстановление и переезд
#   ./db.sh import /var/backups/patientbase  все базы из дампов (свежий на базу)
#   ./db.sh passwords                   применить пароли из .env
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"

die() { echo "Ошибка: $*" >&2; exit 1; }

# Значение из .env без выполнения файла и без кавычек.
env_get() {
    [ -f .env ] || return 0
    local line
    line="$(grep -E "^[[:space:]]*$1=" .env | tail -n 1 || true)"
    [ -n "$line" ] || return 0
    printf '%s' "${line#*=}" | tr -d '\r' | sed -e 's/^"//' -e 's/"$//' -e "s/^'//" -e "s/'$//"
}

require_env() {
    local value
    value="$(env_get "$1")"
    [ -n "$value" ] || die "$1 не задан в .env (см. .env.example)"
    case "$value" in
    change-me | ПОМЕНЯТЬ*) die "$1 в .env все еще содержит заглушку" ;;
    esac
    printf '%s' "$value"
}

psql_admin() {
    docker compose exec -T db psql -U postgres -q -v ON_ERROR_STOP=1 "$@"
}

validate_name() {
    [[ "$1" =~ ^[a-z_][a-z0-9_]{0,62}$ ]] ||
        die "Имя базы '$1': строчная латиница, цифры и _ (пример: travma)"
    case "$1" in
    postgres | template0 | template1) die "Имя '$1' занято системой" ;;
    esac
}

db_exists() {
    [ -n "$(psql_admin -d postgres -tA -c "SELECT 1 FROM pg_database WHERE datname = '$1'")" ]
}

# Столбцы таблицы database, которые ждет текущая версия программы (schema.sql в образе).
schema_columns() {
    docker compose exec -T db sh -c \
        "awk '/^CREATE TABLE IF NOT EXISTS database \\(/{f=1;next} f&&/^\\);/{exit} f' /opt/patientbase/schema.sql" |
        sed -n 's/^[[:space:]]*\([a-zA-Z_][a-zA-Z0-9_]*\)[[:space:]].*/\1/p' |
        tr '[:upper:]' '[:lower:]' | sort -u
}

db_columns() {
    psql_admin -d "$1" -tA -c "SELECT column_name FROM information_schema.columns
                                WHERE table_schema = 'public' AND table_name = 'database'" | sort -u
}

# Сверяет набор столбцов базы со schema.sql и печатает их число.
# Расхождение — только примечание: у тестовых отделений схема может отличаться,
# восстановление из-за этого не прерывается.
verify_schema() {
    local name="$1" expected actual columns missing extra
    expected="$(schema_columns)"
    [ -n "$expected" ] || die "Не удалось прочитать схему из /opt/patientbase/schema.sql"
    actual="$(db_columns "$name")"
    [ -n "$actual" ] || die "В базе '$name' нет таблицы database — это точно дамп PatientBase?"
    columns="$(printf '%s\n' "$actual" | wc -l | tr -d '[:space:]')"

    missing="$(comm -23 <(printf '%s\n' "$expected") <(printf '%s\n' "$actual") | tr '\n' ' ')"
    missing="${missing% }"
    extra="$(comm -13 <(printf '%s\n' "$expected") <(printf '%s\n' "$actual") | tr '\n' ' ')"
    extra="${extra% }"

    if [ -n "$missing" ] || [ -n "$extra" ]; then
        echo "Примечание: схема '$name' отличается от schema.sql (для тестовых баз это нормально):" >&2
        [ -z "$missing" ] || echo "  нет столбцов: $missing" >&2
        [ -z "$extra" ] || echo "  лишние столбцы: $extra" >&2
    fi
    printf '%s' "$columns"
}

print_settings() {
    local name="$1" columns="$2" pass port host_ip
    pass="$(require_env PB_DB_PASS)"
    port="$(env_get PB_PORT)"; port="${port:-5432}"
    host_ip="$(hostname -I 2>/dev/null | awk '{print $1}' || true)"
    cat <<EOF

проверка: $columns столбцов в таблице database

База '$name' готова. В settings.ini клиента этого отделения:

  [database]
  host=${host_ip:-<IP-сервера>}
  port=$port
  name=$name
  user=$(require_env PB_DB_USER)
  password=$pass
EOF
}

cmd_add() {
    local name="" from="" if_not_exists=0
    while [ $# -gt 0 ]; do
        case "$1" in
        --from)
            [ $# -ge 2 ] || die "После --from нужно имя базы-образца"
            from="$2"; shift 2
            ;;
        --from=*) from="${1#*=}"; shift ;;
        --if-not-exists) if_not_exists=1; shift ;;
        -*) die "Неизвестный параметр: $1 (см. --help)" ;;
        *) name="$1"; shift ;;
        esac
    done
    [ -n "$name" ] || die "Не указано имя базы (пример: ./db.sh add travma)"
    validate_name "$name"
    [ -z "$from" ] || validate_name "$from"
    [ "$from" != "$name" ] || die "--from не может совпадать с именем новой базы"

    local user columns
    user="$(require_env PB_DB_USER)"

    if db_exists "$name"; then
        [ "$if_not_exists" = 1 ] || die "База '$name' уже существует"
        echo "База '$name' уже есть — пропускаю создание"
    else
        if [ -n "$from" ]; then
            db_exists "$from" || die "Базы-образца '$from' нет на сервере"
            echo "Копирую '$from' -> '$name' (клиентов '$from' отключу на время копирования)"
            psql_admin -d postgres -c "SELECT pg_terminate_backend(pid) FROM pg_stat_activity
                                       WHERE datname = '$from' AND pid <> pg_backend_pid()" >/dev/null
            psql_admin -d postgres -c "CREATE DATABASE \"$name\" OWNER \"$user\" ENCODING 'UTF8' TEMPLATE \"$from\""
        else
            psql_admin -d postgres -c "CREATE DATABASE \"$name\" OWNER \"$user\" ENCODING 'UTF8' TEMPLATE template0 LC_COLLATE 'en_US.UTF-8' LC_CTYPE 'en_US.UTF-8'"
        fi
        docker compose exec -T -e PGOPTIONS='-c client_min_messages=warning' db \
            psql -U "$user" -d "$name" -q -v ON_ERROR_STOP=1 -f /opt/patientbase/schema.sql
    fi

    columns="$(verify_schema "$name")"
    print_settings "$name" "$columns"
}

cmd_list() {
    echo "Базы на сервере:"
    psql_admin -d postgres -tA -c "SELECT datname || '  (' || pg_size_pretty(pg_database_size(datname)) || ')'
                                   FROM pg_database
                                   WHERE datallowconn AND NOT datistemplate
                                   ORDER BY datname"
}

cmd_check() {
    local name="${1:-}" columns
    [ -n "$name" ] || name="$(env_get PB_DB_NAME)"
    case "$name" in
    "" | change-me | ПОМЕНЯТЬ*) die "Укажите имя базы: ./db.sh check <имя>" ;;
    esac
    echo "ssl: $(psql_admin -d "$name" -tA -c 'SHOW ssl' | tr -d '[:space:]')"
    echo "cyrillic ILIKE (expect t): $(psql_admin -d "$name" -tA -c "SELECT 'ЖЕНЯ' ILIKE 'женя'" | tr -d '[:space:]')"
    columns="$(verify_schema "$name")"
    echo "columns in database: $columns"
}

cmd_backup() {
    local out="${PB_BACKUP_DIR:-$PWD/backups}" keep="${PB_BACKUP_KEEP_DAYS:-30}"
    local stamp db
    umask 077
    mkdir -p "$out"
    chmod 700 "$out"
    stamp="$(date +%F_%H%M%S)"
    echo "Бэкап в $out ($stamp)"

    while IFS= read -r db; do
        [ -n "$db" ] || continue
        echo "  $db"
        # </dev/null: иначе pg_dump съест остаток списка баз из stdin цикла.
        docker compose exec -T db pg_dump -U postgres -Fc "$db" </dev/null \
            >"$out/$db-$stamp.dump.tmp"
        mv "$out/$db-$stamp.dump.tmp" "$out/$db-$stamp.dump"
    done < <(psql_admin -d postgres -tA -c "SELECT datname FROM pg_database
        WHERE datallowconn AND NOT datistemplate AND datname <> 'postgres'
        ORDER BY datname")

    docker compose exec -T db pg_dumpall -U postgres --globals-only </dev/null \
        >"$out/globals-$stamp.sql.tmp"
    mv "$out/globals-$stamp.sql.tmp" "$out/globals-$stamp.sql"

    find "$out" -maxdepth 1 -type f \( -name '*.dump' -o -name 'globals-*.sql' -o -name '*.tmp' \) \
        -mtime +"$keep" -delete
    echo "Готово. Хранение: $keep дней."
}

cmd_restore() {
    [ $# -ge 2 ] || die "Использование: ./db.sh restore <имя> <файл.dump|файл.sql> [--force]"
    local name="$1" file="$2" force=0 user columns
    shift 2
    for arg in "$@"; do
        case "$arg" in
        --force) force=1 ;;
        *) die "Неизвестный параметр: $arg" ;;
        esac
    done
    [ -f "$file" ] || die "Файл не найден: $file"
    case "$(basename "$file")" in
    globals-*)
        die "globals-*.sql — это дамп ролей, а не базы. Роль клиента создается автоматически; чтобы сохранить старый пароль, впишите его в PB_DB_PASS в .env до первого запуска."
        ;;
    esac
    validate_name "$name"
    user="$(require_env PB_DB_USER)"

    if db_exists "$name"; then
        [ "$force" = 1 ] || die "База '$name' уже существует. Перезаписать: ./db.sh restore $name $file --force"
        psql_admin -d postgres -c "SELECT pg_terminate_backend(pid) FROM pg_stat_activity
                                   WHERE datname = '$name' AND pid <> pg_backend_pid()" >/dev/null
        psql_admin -d postgres -c "DROP DATABASE \"$name\""
    fi
    psql_admin -d postgres -c "CREATE DATABASE \"$name\" OWNER \"$user\" ENCODING 'UTF8' TEMPLATE template0 LC_COLLATE 'en_US.UTF-8' LC_CTYPE 'en_US.UTF-8'"

    echo "Восстанавливаю '$file' -> '$name'"
    # От имени клиентской роли и с --no-owner: объекты принадлежат pb, владелец
    # из старого дампа (мог быть другим) не мешает.
    case "$file" in
    *.sql) docker compose exec -T db psql -U "$user" -d "$name" -v ON_ERROR_STOP=1 -q -f - <"$file" ;;
    *) docker compose exec -T db pg_restore -U "$user" -d "$name" \
           --no-owner --no-privileges --exit-on-error <"$file" ;;
    esac

    columns="$(verify_schema "$name")"
    echo "Готово: $columns столбцов в таблице database."
}

cmd_passwords() {
    local user pass admin
    user="$(require_env PB_DB_USER)"
    pass="$(require_env PB_DB_PASS)"
    admin="$(require_env PB_ADMIN_PASS)"
    validate_name "$user"
    [ -n "$(psql_admin -d postgres -tA -c "SELECT 1 FROM pg_roles WHERE rolname = '$user'")" ] ||
        die "Роли '$user' нет на сервере: PB_DB_USER задается при первичной настройке.
Верните прежнее значение PB_DB_USER в .env или пересоздайте volume (данные пропадут)."

    psql_admin -d postgres \
        -v pb_user="$user" -v pb_pass="$pass" -v admin_pass="$admin" <<'SQL'
SET password_encryption = 'scram-sha-256';
ALTER ROLE :"pb_user" WITH PASSWORD :'pb_pass';
ALTER ROLE postgres WITH PASSWORD :'admin_pass';
SQL

    cat <<EOF
Пароли обновлены:
  $user — из PB_DB_PASS
  postgres — из PB_ADMIN_PASS

Не забудьте обновить password в settings.ini на клиентских машинах.
EOF
}

usage() {
    cat <<'EOF'
Использование: ./db.sh <команда> [аргументы]

  add <имя> [--from <образец>] [--if-not-exists]  база отделения со схемой
  list                                            список баз
  check [имя]                                     проверки сервера и схемы
  backup                                          дамп всех баз в ./backups
  restore <имя> <файл> [--force]                  восстановление и переезд
  import <каталог>                                все базы из дампов (свежий на базу)
  passwords                                       применить пароли из .env

Параметры (пароли, порт, имя первой базы) — в .env, шаблон .env.example.
EOF
}

# Импорт всех дампов из каталога (например, /var/backups/patientbase).
# Для каждой базы берется самый свежий дамп; существующие базы перезаписываются.
cmd_import() {
    local dir="${1:-}" file name
    [ -n "$dir" ] || die "Использование: ./db.sh import <каталог с *.dump>"
    [ -d "$dir" ] || die "Каталог не найден: $dir"

    local files=("$dir"/*.dump)
    [ -e "${files[0]}" ] || die "В '$dir' нет файлов *.dump (сначала сделайте бэкап старого сервера)"

    local -A latest=()
    for file in "${files[@]}"; do
        name="$(basename "$file" .dump)"
        name="$(printf '%s' "$name" | sed -E 's/-[0-9]{4}-[0-9]{2}-[0-9]{2}_[0-9]{6}$//')"
        case "$name" in
        globals*) continue ;;
        esac
        validate_name "$name"
        latest["$name"]="$file"
    done
    [ ${#latest[@]} -gt 0 ] || die "В '$dir' нет дампов баз"

    echo "Импорт из '$dir' (по самому свежему дампу на базу):"
    for name in $(printf '%s\n' "${!latest[@]}" | sort); do
        echo
        echo "== $name =="
        cmd_restore "$name" "${latest[$name]}" --force
    done
}

case "${1:-}" in
"" | -h | --help)
    usage
    exit 0
    ;;
esac

command -v docker >/dev/null 2>&1 || die "Docker не установлен. См. README.md"
[ -n "$(docker compose ps -q db 2>/dev/null)" ] ||
    die "Контейнер PatientBase не запущен. Запустите ./setup.sh"

cmd="$1"
shift
case "$cmd" in
add) cmd_add "$@" ;;
list) cmd_list "$@" ;;
check) cmd_check "$@" ;;
backup) cmd_backup "$@" ;;
restore) cmd_restore "$@" ;;
import) cmd_import "$@" ;;
passwords) cmd_passwords "$@" ;;
*) die "Неизвестная команда: $cmd (см. --help)" ;;
esac
