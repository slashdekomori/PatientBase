"""Минимальный клиент PostgreSQL по протоколу wire v3, только стандартная библиотека.

Нужен скриптам db-migration, чтобы переезжать и загружать настройки без установки
`psql`. Поддерживает TLS, SCRAM-SHA-256, MD5, пароль в открытом виде, простые
запросы и COPY ... FROM STDIN (CSV).
"""

import base64
import hashlib
import hmac
import os
import socket
import ssl
import struct

_SSL_REQUEST = 80877103
_PROTOCOL_V3 = 196608


class PgError(Exception):
    def __init__(self, message, code=None, detail=None, hint=None):
        super().__init__(message)
        self.message = message
        self.code = code
        self.detail = detail
        self.hint = hint

    def __str__(self):
        text = self.message
        if self.detail:
            text += f"\n  Подробности: {self.detail}"
        if self.hint:
            text += f"\n  Подсказка: {self.hint}"
        return text


def _parse_error(payload):
    fields = {}
    i = 0
    while i < len(payload) and payload[i] != 0:
        key = chr(payload[i])
        i += 1
        end = payload.find(b"\0", i)
        if end < 0:
            end = len(payload)
        fields[key] = payload[i:end].decode("utf-8", "replace")
        i = end + 1
    return PgError(
        fields.get("M", "ошибка PostgreSQL"),
        code=fields.get("C"),
        detail=fields.get("D"),
        hint=fields.get("H"),
    )


def _parse_scram_attrs(data):
    result = {}
    for part in data.split(b","):
        if b"=" in part:
            key, value = part.split(b"=", 1)
            result[key] = value
    return result


class Connection:
    def __init__(
        self,
        host,
        dbname,
        user,
        password,
        port=5432,
        sslmode="require",
        connect_timeout=10,
        timeout=120,
    ):
        self.host = host
        self.port = int(port)
        self.dbname = dbname
        self.user = user
        self.password = password
        self.sslmode = sslmode
        self.sock = None
        self._connect(connect_timeout, timeout)

    # ---------- низкий уровень ----------

    def _connect(self, connect_timeout, timeout):
        try:
            sock = socket.create_connection((self.host, self.port), timeout=connect_timeout)
        except OSError as exc:
            raise PgError(
                f"Не удалось подключиться к {self.host}:{self.port}: {exc}"
            ) from exc

        try:
            if self.sslmode != "disable":
                sock.sendall(struct.pack("!II", 8, _SSL_REQUEST))
                answer = self._recv_exact(sock, 1)
                if answer == b"S":
                    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                    ctx.check_hostname = False
                    ctx.verify_mode = ssl.CERT_NONE
                    sock = ctx.wrap_socket(sock)
                elif answer == b"N":
                    if self.sslmode == "require":
                        raise PgError(
                            "Сервер не поддерживает SSL, а подключение без SSL запрещено. "
                            "Нужен PostgreSQL с ssl=on (см. server/docker) или --sslmode disable."
                        )
                else:
                    raise PgError("Сервер неожиданно ответил на SSL-запрос.")
            sock.settimeout(timeout)
            self.sock = sock
            self._startup()
        except Exception:
            try:
                sock.close()
            except OSError:
                pass
            raise

    def _recv_exact(self, sock, size):
        buf = bytearray()
        while len(buf) < size:
            chunk = sock.recv(size - len(buf))
            if not chunk:
                raise PgError("Сервер разорвал соединение.")
            buf.extend(chunk)
        return bytes(buf)

    def _read_exact(self, size):
        return self._recv_exact(self.sock, size)

    def _send_msg(self, kind, payload=b""):
        self.sock.sendall(kind + struct.pack("!I", len(payload) + 4) + payload)

    def _read_msg(self):
        kind = self._read_exact(1)
        length = struct.unpack("!I", self._read_exact(4))[0]
        if length < 4:
            raise PgError("Поврежденное сообщение от сервера.")
        return kind, self._read_exact(length - 4)

    def _startup(self):
        params = {
            "user": self.user,
            "database": self.dbname,
            "client_encoding": "UTF8",
            "application_name": "patientbase-db-migration",
        }
        payload = struct.pack("!I", _PROTOCOL_V3)
        for key, value in params.items():
            payload += key.encode("utf-8") + b"\0" + value.encode("utf-8") + b"\0"
        payload += b"\0"
        self.sock.sendall(struct.pack("!I", len(payload) + 4) + payload)

        while True:
            kind, data = self._read_msg()
            if kind == b"R":
                if len(data) < 4:
                    raise PgError("Поврежденный ответ аутентификации.")
                code = struct.unpack("!I", data[:4])[0]
                if code == 0:
                    continue
                if code == 3:  # cleartext
                    self._send_msg(b"p", self.password.encode("utf-8") + b"\0")
                elif code == 5:  # md5
                    salt = data[4:8]
                    inner = hashlib.md5(
                        (self.password + self.user).encode("utf-8")
                    ).hexdigest().encode("ascii")
                    outer = hashlib.md5(inner + salt).hexdigest().encode("ascii")
                    self._send_msg(b"p", b"md5" + outer + b"\0")
                elif code == 10:  # SASL
                    mechanisms = data[4:].split(b"\0")
                    if b"SCRAM-SHA-256" not in mechanisms:
                        raise PgError(
                            "Сервер требует неподдерживаемый способ входа (нужен SCRAM-SHA-256)."
                        )
                    self._auth_scram()
                elif code == 12:  # SASLFinal уже обработан в _auth_scram
                    continue
                else:
                    raise PgError(f"Неподдерживаемый способ аутентификации PostgreSQL: {code}")
            elif kind == b"E":
                raise _parse_error(data)
            elif kind in (b"S", b"K", b"N"):
                continue
            elif kind == b"Z":
                return
            else:
                raise PgError(f"Неожиданное сообщение от сервера: {kind!r}")

    def _auth_scram(self):
        client_nonce = base64.b64encode(os.urandom(18)).rstrip(b"=")
        client_first_bare = b"n=,r=" + client_nonce
        initial = b"n,," + client_first_bare
        self._send_msg(
            b"p",
            b"SCRAM-SHA-256\0" + struct.pack("!I", len(initial)) + initial,
        )

        kind, data = self._read_msg()
        if kind == b"E":
            raise _parse_error(data)
        if kind != b"R" or len(data) < 4 or struct.unpack("!I", data[:4])[0] != 11:
            raise PgError("Ожидался ответ SCRAM-SHA-256.")
        server_first = data[4:]
        attrs = _parse_scram_attrs(server_first)
        if b"r" not in attrs or b"s" not in attrs or b"i" not in attrs:
            raise PgError("Некорректный ответ сервера при входе.")
        server_nonce = attrs[b"r"]
        if not server_nonce.startswith(client_nonce):
            raise PgError("Сервер прислал неверный nonce.")
        salt = base64.b64decode(attrs[b"s"])
        iterations = int(attrs[b"i"])

        salted = hashlib.pbkdf2_hmac(
            "sha256", self.password.encode("utf-8"), salt, iterations
        )
        client_key = hmac.new(salted, b"Client Key", hashlib.sha256).digest()
        stored_key = hashlib.sha256(client_key).digest()
        client_final_no_proof = b"c=biws,r=" + server_nonce
        auth_message = (
            client_first_bare + b"," + server_first + b"," + client_final_no_proof
        )
        client_sig = hmac.new(stored_key, auth_message, hashlib.sha256).digest()
        proof = bytes(a ^ b for a, b in zip(client_key, client_sig))
        proof_b64 = base64.b64encode(proof)
        self._send_msg(
            b"p", client_final_no_proof + b",p=" + proof_b64
        )

        kind, data = self._read_msg()
        if kind == b"E":
            raise _parse_error(data)
        if kind != b"R" or len(data) < 4 or struct.unpack("!I", data[:4])[0] != 12:
            raise PgError("Ожидался финальный ответ SCRAM-SHA-256.")
        final_attrs = _parse_scram_attrs(data[4:])
        if b"e" in final_attrs:
            raise PgError(
                "Сервер отклонил вход: "
                + final_attrs[b"e"].decode("utf-8", "replace")
            )
        server_key = hmac.new(salted, b"Server Key", hashlib.sha256).digest()
        expected = base64.b64encode(
            hmac.new(server_key, auth_message, hashlib.sha256).digest()
        )
        if final_attrs.get(b"v") != expected:
            raise PgError("Не удалось проверить подпись сервера (SCRAM).")

    # ---------- запросы ----------

    def _parse_data_row(self, payload):
        count = struct.unpack("!H", payload[:2])[0]
        offset = 2
        row = []
        for _ in range(count):
            length = struct.unpack("!i", payload[offset : offset + 4])[0]
            offset += 4
            if length == -1:
                row.append(None)
            else:
                row.append(payload[offset : offset + length].decode("utf-8"))
                offset += length
        return row

    def _read_results(self):
        rows = []
        tag = None
        error = None
        while True:
            kind, data = self._read_msg()
            if kind == b"D":
                rows.append(self._parse_data_row(data))
            elif kind == b"C":
                tag = data.rstrip(b"\0").decode("utf-8", "replace")
            elif kind == b"E":
                error = _parse_error(data)
            elif kind == b"Z":
                if error is not None:
                    raise error
                return rows, tag
            # T, N, S, I и прочие игнорируем

    def execute(self, sql):
        """Выполняет SQL (можно несколько команд через ;) и возвращает (строки, тег)."""
        self._send_msg(b"Q", sql.encode("utf-8") + b"\0")
        return self._read_results()

    def scalar(self, sql):
        rows, _ = self.execute(sql)
        if not rows or not rows[0]:
            return None
        return rows[0][0]

    def copy_csv(self, sql, chunks):
        """COPY ... FROM STDIN. chunks — итератор bytes с CSV-данными."""
        self._send_msg(b"Q", sql.encode("utf-8") + b"\0")

        while True:
            kind, data = self._read_msg()
            if kind == b"N":
                continue
            if kind == b"G":
                break
            if kind == b"E":
                error = _parse_error(data)
                try:
                    self._read_results()
                except PgError:
                    pass
                raise error
            if kind == b"Z":
                raise PgError("Сервер не начал COPY.")
            if kind == b"T":
                continue
            raise PgError(f"Неожиданный ответ на COPY: {kind!r}")

        try:
            for chunk in chunks:
                if chunk:
                    self._send_msg(b"d", chunk)
        except Exception:
            try:
                self._send_msg(b"f", b"client error\0")
                self._read_results()
            except Exception:
                pass
            raise
        self._send_msg(b"c")
        _, tag = self._read_results()
        return tag

    def close(self):
        if self.sock is None:
            return
        try:
            self.sock.sendall(b"X" + struct.pack("!I", 4))
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass
        self.sock = None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False
