.intel_syntax noprefix

# ==============================================================================
# GLOBAL CONSTANTS
# ==============================================================================

# Connection
.equ INADDR_ANY,            0
.equ SOCK_STREAM,           1
.equ AF_INET,               2

# Operation
.equ SOL_SOCKET,            1
.equ SO_REUSEADDR,          2
.equ SO_REUSEPORT,         15       # Linux: allow N workers to bind the same port

# Overridable at assembly time, e.g. `as --defsym SERVER_PORT=8081`.
.ifndef SERVER_PORT
.equ SERVER_PORT,          80
.endif
.ifndef WORKER_CORES
.equ WORKER_CORES,          4
.endif
.equ BACKLOG,            1024

# HTTP
.equ MAX_OTHER_HDRS,       16       # More than 16 custom headers: REQ_F_ERR_HDR_LIMIT
.equ READ_TIMEOUT,        500       # 500 ms
.equ MAX_HEADER_SIZE,    1024       # 1 KB limit
.equ MAX_BODY_SIZE,      1024       # 1 KB limit
.equ MAX_CONN,             64       # One connection per request slot
.ifndef KEEPALIVE_TIMEOUT_MS
.equ KEEPALIVE_TIMEOUT_MS, 30000    # Drop idle keep-alive connections after 30s
.endif

# Max size: 2 KB. Remember: req_buffers is 128 KB by default!
.equ MAX_REQUEST_SIZE, MAX_HEADER_SIZE + MAX_BODY_SIZE

# Linux socket flags
.equ SOCK_NONBLOCK,    0x800
.equ SO_SNDTIMEO,      21
.equ SEND_TIMEOUT_S,   10
.equ IPPROTO_TCP,      6
.equ TCP_NODELAY,      1

# io_uring
.equ SYS_IO_URING_SETUP,     425
.equ SYS_IO_URING_ENTER,     426
.equ SYS_MMAP,               9
.equ SYS_TIMERFD_CREATE,     283
.equ SYS_TIMERFD_SETTIME,    286
.equ PROT_READ_WRITE,        3
.equ MAP_SHARED_POPULATE,    0x8001
.equ CLOCK_MONOTONIC,        1
.equ TFD_NONBLOCK,           0x800
.equ IORING_ENTER_GETEVENTS, 1
.equ IORING_OFF_SQ_RING,     0
.equ IORING_OFF_CQ_RING,     0x8000000
.equ IORING_OFF_SQES,        0x10000000
.equ IORING_SETUP_COOP_TASKRUN,   (1 << 8)
.equ IORING_SETUP_SINGLE_ISSUER,  (1 << 12)
.equ IORING_SETUP_DEFER_TASKRUN,  (1 << 13)
.equ RING_SETUP_FLAGS,            (IORING_SETUP_COOP_TASKRUN | IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN)
.equ IORING_OP_ACCEPT,       13
.equ IORING_OP_OPENAT,       18
.equ IORING_OP_CLOSE,        19
.equ IORING_OP_READ,         22
.equ IORING_OP_SEND,         26
.equ IORING_OP_RECV,         27
.equ AT_FDCWD,               -100
.equ MSG_NOSIGNAL,           0x4000
.equ MSG_DONTWAIT,           0x40
.equ MSG_MORE,               0x8000
.equ IOSQE_CQE_SKIP_SUCCESS, (1 << 6)
# Size of one submission queue: enough for a full CQ drain that starts an
# open and a close per connection, plus pending sends.
.equ RING_ENTRIES,           256
.equ RESP_BUF_SIZE,          2048
# user_data tag in the low byte: op | (slot << 8)
.equ RING_OP_ACCEPT,         1
.equ RING_OP_RECV,           2
.equ RING_OP_TIMER,          3
.equ RING_OP_OPEN,           4
.equ RING_OP_SEND,           5
.equ RING_OP_CLOSE,          6
.equ RESP_F_KEEPALIVE,       (1 << 0)
.equ RESP_F_ACTIVE,          (1 << 1)

# ==============================================================================
# BSS DATA
# ==============================================================================

.section .bss
.align 64
active_mask: .quad 0                # 64-bit slot tracker (0 = free, 1 = busy)

.align 8
handler_fn: .quad 0                 # Optional user route handler (http_start_server)

.align 64
req_structs: .zero (64 * 64)        # 4 KB: 64 cache-line aligned structs

.align 64
req_buffers: .zero (64 * 2048)      # 128 KB: 64 raw request buffers (2 KB each)

# ------------------------------------------------------------------------------
# io_uring state (one private ring per worker process after fork)
#
# The completion queue is the only source of events: the worker submits SQEs for
# accept, recv and a periodic idle-reap timer, then blocks in io_uring_enter
# waiting for CQEs. No epoll, no readiness polling.
# ------------------------------------------------------------------------------
.align 64
conn_len: .zero (MAX_CONN * 2)      # Bytes buffered per connection slot

.align 8
worker_lfd: .quad 0                 # This worker's listening socket
ring_fd:        .quad 0             # io_uring instance fd
ring_sq_head:   .quad 0             # &sq.head (kernel advances)
ring_sq_tail:   .quad 0             # &sq.tail (we advance)
ring_sq_array:  .quad 0             # sq.array[] (u32 indices)
ring_sq_mask:   .quad 0             # sq ring mask
ring_sq_pending:.quad 0             # SQEs queued since last submit
ring_local_tail:.quad 0             # our monotonic sq tail
ring_cq_head:   .quad 0             # &cq.head (we advance)
ring_cq_tail:   .quad 0             # &cq.tail (kernel advances)
ring_cq_mask:   .quad 0             # cq ring mask
local_cq_head:  .quad 0             # our monotonic cq head
ring_sqes:      .quad 0             # SQE array base
ring_cqes:      .quad 0             # CQE array base
ring_tfd:       .quad 0             # timerfd for the periodic idle-reap timer
ring_timer_buf: .quad 0             # 8-byte read buffer for the timerfd

# Per-slot asynchronous static-file response state (one in flight per slot).
.align 64
slot_resp_flags:    .zero (MAX_CONN * 8)
slot_resp_fd:       .zero (MAX_CONN * 8)
slot_resp_size:     .zero (MAX_CONN * 8)
slot_resp_hdr_len:  .zero (MAX_CONN * 8)
slot_resp_body_len: .zero (MAX_CONN * 8)
slot_resp_sent:     .zero (MAX_CONN * 8)
slot_resp_file_off: .zero (MAX_CONN * 8)
slot_resp_consumed: .zero (MAX_CONN * 8)
slot_coalesce_cnt:  .zero (MAX_CONN * 8)

.align 64
slot_statbuf:  .zero (MAX_CONN * 256)
slot_resp_buf: .zero (MAX_CONN * RESP_BUF_SIZE)

# ==============================================================================
# STRUCTS
# ==============================================================================

# ==============================================================================
# HTTP REQUEST STRUCT
# ==============================================================================

# ==============================================================================
# HTTP REQUEST STRUCT
# ==============================================================================

# ==============================================================================
# STRUCT: http_request (Exactly 64 bytes / 1 Full CPU Cache Line)
# Natural alignment preserved. Zero bytes wasted.
# ==============================================================================
# Offset | Size | Field            | Description
# -------+------+------------------+--------------------------------------------
# +0     | 8    | flags            | 64-bit Bitmask (Method, HTTP ver, VIP flags)
# +8     | 2    | uri_off          | 16-bit offset to Path start
# +10    | 2    | uri_len          | 16-bit length of Path (stops before '?')
# +12    | 2    | query_off        | 16-bit offset to Query params (after '?')
# +14    | 2    | query_len        | 16-bit length of Query params
# +16    | 2    | host_off         | 16-bit offset to Host value
# +18    | 2    | host_len         | 16-bit length of Host value
# +20    | 2    | auth_off         | 16-bit offset to Authorization value
# +22    | 2    | auth_len         | 16-bit length of Authorization value
# +24    | 2    | cookie_off       | 16-bit offset to Cookie value
# +26    | 2    | cookie_len       | 16-bit length of Cookie value
# +28    | 2    | ua_off           | 16-bit offset to User-Agent value
# +30    | 2    | ua_len           | 16-bit length of User-Agent value
# +32    | 2    | content_type_off | 16-bit offset to Content-Type string
# +34    | 2    | content_type_len | 16-bit length of Content-Type string
# +36    | 2    | referer_off      | 16-bit offset to Referer value
# +38    | 2    | referer_len      | 16-bit length of Referer value
# +40    | 4    | body_len         | 32-bit byte count of Body (aligned to 4)
# +44    | 2    | body_off         | 16-bit offset to Body start (aligned to 2)
# +46    | 1    | route_id         | 8-bit Target endpoint ID (0..255)
# +47    | 1    | status_enum      | 8-bit Compact HTTP status enum (0..255)
# +48    | 8    | other_hdrs_ptr   | 64-bit pointer to unknown headers array
# +56    | 4    | client_fd        | 32-bit client socket descriptor
# +60    | 2    | other_count      | Number of unknown headers parsed
# +62    | 2    | client_port      | 16-bit client port (little endian)
# ------------------------------------------------------------------------------

.equ REQ_OFF_FLAGS,        0
.equ REQ_OFF_URI_OFF,      8
.equ REQ_OFF_URI_LEN,     10
.equ REQ_OFF_QUERY_OFF,   12
.equ REQ_OFF_QUERY_LEN,   14
.equ REQ_OFF_HOST_OFF,    16
.equ REQ_OFF_HOST_LEN,    18
.equ REQ_OFF_AUTH_OFF,    20
.equ REQ_OFF_AUTH_LEN,    22
.equ REQ_OFF_COOKIE_OFF,  24
.equ REQ_OFF_COOKIE_LEN,  26
.equ REQ_OFF_UA_OFF,      28
.equ REQ_OFF_UA_LEN,      30
.equ REQ_OFF_CT_OFF,      32
.equ REQ_OFF_CT_LEN,      34
.equ REQ_OFF_REF_OFF,     36
.equ REQ_OFF_REF_LEN,     38
.equ REQ_OFF_BODY_LEN,    40
.equ REQ_OFF_BODY_OFF,    44
.equ REQ_OFF_ROUTE_ID,    46
.equ REQ_OFF_STATUS_ENUM, 47
.equ REQ_OFF_OTHER_PTR,   48
.equ REQ_OFF_CLIENT_FD,   56
.equ REQ_OFF_OTHER_CNT,   60
.equ REQ_OFF_CLIENT_PORT, 62
.equ HTTP_REQ_SIZE,       64

# ==============================================================================
# COMPACT HTTP STATUS ENUMS (8-bit)
# ==============================================================================
.equ STATUS_200_OK,                  0
.equ STATUS_201_CREATED,             1
.equ STATUS_204_NO_CONTENT,          2
.equ STATUS_206_PARTIAL_CONTENT,     3
.equ STATUS_301_MOVED_PERMANENTLY,   4
.equ STATUS_302_FOUND,               5
.equ STATUS_304_NOT_MODIFIED,        6
.equ STATUS_400_BAD_REQUEST,         7
.equ STATUS_401_UNAUTHORIZED,        8
.equ STATUS_403_FORBIDDEN,           9
.equ STATUS_404_NOT_FOUND,          10
.equ STATUS_405_METHOD_NOT_ALLOWED, 11
.equ STATUS_413_PAYLOAD_TOO_LARGE,  12
.equ STATUS_415_UNSUPPORTED_MEDIA,  13
.equ STATUS_416_RANGE_NOT_SATISFIED,14
.equ STATUS_429_TOO_MANY_REQUESTS,  15
.equ STATUS_431_HEADERS_TOO_LARGE,  16
.equ STATUS_500_INTERNAL_ERROR,     17
.equ STATUS_501_NOT_IMPLEMENTED,    18
.equ STATUS_502_BAD_GATEWAY,        19
.equ STATUS_503_SERVICE_UNAVAILABLE,20
.equ STATUS_504_GATEWAY_TIMEOUT,    21

# ==============================================================================
# HTTP REQUEST FLAGS (64-bit Bitmask)
# ==============================================================================

# ------------------------------------------------------------------------------
# HTTP Methods (Bits 0-7)
# ------------------------------------------------------------------------------
.equ REQ_METHOD_UNKNOWN,    0
.equ REQ_METHOD_GET,        (1 << 0)
.equ REQ_METHOD_POST,       (1 << 1)
.equ REQ_METHOD_PUT,        (1 << 2)
.equ REQ_METHOD_DELETE,     (1 << 3)
.equ REQ_METHOD_HEAD,       (1 << 4)
.equ REQ_METHOD_OPTIONS,    (1 << 5)
.equ REQ_METHOD_PATCH,      (1 << 6)
.equ REQ_METHOD_CONNECT,    (1 << 7)

# Mask to isolate method bits (0-7)
.equ REQ_METHOD_MASK,       0xFF

# ------------------------------------------------------------------------------
# HTTP Protocol Versions (Bits 8-11)
# ------------------------------------------------------------------------------
.equ REQ_VER_10,            (1 << 8)
.equ REQ_VER_11,            (1 << 9)
.equ REQ_VER_20,            (1 << 10)
.equ REQ_VER_30,            (1 << 11)

.equ REQ_VER_MASK,          (0xF << 8)

# ------------------------------------------------------------------------------
# VIP Header Presence Indicators (Bits 12-19)
# Lets your router skip parsing if a header was never supplied
# ------------------------------------------------------------------------------
.equ REQ_F_HAS_HOST,        (1 << 12)
.equ REQ_F_HAS_AUTH,        (1 << 13)
.equ REQ_F_HAS_COOKIE,      (1 << 14)
.equ REQ_F_HAS_UA,          (1 << 15)
.equ REQ_F_HAS_REFERER,     (1 << 16)
.equ REQ_F_HAS_CT,          (1 << 17)   # Content-Type provided
.equ REQ_F_HAS_ACCEPT,      (1 << 18)
.equ REQ_F_HAS_ORIGIN,      (1 << 19)   # CORS origin header present

# ------------------------------------------------------------------------------
# Connection & Transport State (Bits 20-27)
# ------------------------------------------------------------------------------
.equ REQ_F_KEEPALIVE,       (1 << 20)   # Connection: keep-alive (or default in 1.1)
.equ REQ_F_CLOSE,           (1 << 21)   # Connection: close
.equ REQ_F_CHUNKED,         (1 << 22)   # Transfer-Encoding: chunked
.equ REQ_F_UPGRADE,         (1 << 23)   # Connection: Upgrade (e.g. WebSocket)
.equ REQ_F_GZIP_ACCEPTED,   (1 << 24)   # Accept-Encoding includes gzip
.equ REQ_F_TLS,             (1 << 25)   # Set if request arrived over TLS/HTTPS

# ------------------------------------------------------------------------------
# Body & Content-Type Enums (Bits 28-35)
# Classifies payload instantly so routes don't run string checks
# ------------------------------------------------------------------------------
.equ REQ_F_HAS_BODY,        (1 << 28)   # Content-Length > 0 or Chunked
.equ REQ_F_CT_JSON,         (1 << 29)   # application/json
.equ REQ_F_CT_URLENCODED,   (1 << 30)   # application/x-www-form-urlencoded
.equ REQ_F_CT_MULTIPART,    (1 << 31)   # multipart/form-data
.equ REQ_F_CT_OCTET,        (1 << 32)   # application/octet-stream
.equ REQ_F_CT_TEXT,         (1 << 33)   # text/plain or text/html

# ------------------------------------------------------------------------------
# Security Violations & Attack Detection (Bits 36-43)
# Reject malicious requests immediately before routing
# ------------------------------------------------------------------------------
.equ REQ_F_ERR_BAD_URI,     (1 << 36)   # Path traversal (../) or invalid chars
.equ REQ_F_ERR_BODY_LARGE,  (1 << 37)   # Content-Length exceeds MAX_BODY_LIMIT
.equ REQ_F_ERR_BAD_VERSION, (1 << 38)   # Unsupported protocol version
.equ REQ_F_ERR_SMUGGLING,   (1 << 39)   # Both Content-Length AND chunked present (RFC 9112)
.equ REQ_F_ERR_HDR_LIMIT,   (1 << 40)   # Too many headers (exceeded other_cap)
.equ REQ_F_ERR_MULTI_HOST,  (1 << 41)   # Multiple Host headers sent (Host injection)
.equ REQ_F_ERR_INVALID_CHR, (1 << 42)   # Control characters in header values (\0, bare LF)
.equ REQ_F_ERR_MASK,        (0x7F << 36) # Fast branch: test flags, REQ_F_ERR_MASK -> jnz 4xx

# ------------------------------------------------------------------------------
# Flow Control & Body Protocol (Bits 44-46)
# ------------------------------------------------------------------------------
.equ REQ_F_EXPECT_100,      (1 << 44)   # "Expect: 100-continue" (must send 100 before body)
.equ REQ_F_TRAILERS,        (1 << 45)   # "TE: trailers" (chunked trailers expected)
.equ REQ_F_HAS_QUERY,       (1 << 46)   # Query string exists (query_len > 0)

# ------------------------------------------------------------------------------
# Caching & Range Requests (Bits 47-50)
# Enables instant 304 Not Modified and 206 Partial Content
# ------------------------------------------------------------------------------
.equ REQ_F_HAS_IF_MODIFIED, (1 << 47)   # If-Modified-Since present
.equ REQ_F_HAS_IF_NONE_MAT, (1 << 48)   # If-None-Match present (ETag check)
.equ REQ_F_HAS_RANGE,       (1 << 49)   # Range: bytes=... (video streaming / resumption)
.equ REQ_F_CACHE_NO_STORE,  (1 << 50)   # Cache-Control: no-store / no-cache

# ------------------------------------------------------------------------------
# Modern Compression Negotiation (Bits 51-54)
# Lets sendfile serve pre-compressed .br / .gz / .zst directly off disk
# ------------------------------------------------------------------------------
.equ REQ_F_BR_ACCEPTED,     (1 << 51)   # Accept-Encoding: br (Brotli)
.equ REQ_F_ZSTD_ACCEPTED,   (1 << 52)   # Accept-Encoding: zstd (Zstandard)
.equ REQ_F_ACCEPT_JSON,     (1 << 53)   # Accept: application/json
.equ REQ_F_ACCEPT_HTML,     (1 << 54)   # Accept: text/html

# ------------------------------------------------------------------------------
# Route Engine Fast-Paths (Bits 55-58)
# Pre-computed by parser to eliminate branch chains in the router
# ------------------------------------------------------------------------------
.equ REQ_F_PATH_IS_ROOT,    (1 << 55)   # URI is exactly "/"
.equ REQ_F_PATH_IS_STATIC,  (1 << 56)   # Path begins with "/static/" or has file extension
.equ REQ_F_PATH_IS_API,     (1 << 57)   # Path begins with "/api/"
.equ REQ_F_WS_HANDSHAKE,    (1 << 58)   # Upgrade: websocket + Sec-WebSocket-Key

# ------------------------------------------------------------------------------
# Application & Middleware State (Bits 59-63)
# ------------------------------------------------------------------------------
.equ REQ_F_AUTH_VALID,      (1 << 59)   # Auth middleware passed (token/cookie verified)
.equ REQ_F_ROLE_ADMIN,      (1 << 60)   # Client has elevated/admin role
.equ REQ_F_RATE_LIMITED,    (1 << 61)   # Rate limiter tripped (divert to 429 Too Many Requests)
.equ REQ_F_RESP_STREAMING,  (1 << 62)   # Body is chunked stream / SSE (skip Content-Length)
.equ REQ_F_INTERNAL_ERR,    (1 << 63)   # Handler crashed or faulted (divert to 500 handler)

# ==============================================================================
# STRUCT OFFSETS: http_response
# ==============================================================================
.equ RESP_OFF_BUF,     0
.equ RESP_OFF_LEN,     8
.equ RESP_OFF_STATUS, 12
.equ HTTP_RESP_SIZE,  16

# ------------------------------------------------------------------------------
# MACRO: SET_REQ_FLAG flag, base=r12, scr_reg=r10
# Sets \flag in REQ_OFF_FLAGS on the specified http_request struct.
#
# Emits a single, direct 32-bit immediate 'or' if bits fit in 0..30 (positive simm32).
# Routes through \scr_reg for higher bits to bypass x86-64's missing 'or m64, imm64'.
#
# Arguments:
#   flag:    64-bit flag bitmask or expression to set
#   base:    Register pointing to http_request base (defaults to r12)
#   scr_reg: Scratch register for high bits (defaults to r10)
#
# Clobbers:
#   \scr_reg (ONLY when flag exceeds bit 30; untouched on low bits)
# ------------------------------------------------------------------------------
.macro SET_REQ_FLAG flag, base=r12, scr_reg=r10
    .if ((\flag) & ~0x7FFFFFFF)
        # Bits 31 through 63: load full 64-bit mask into scratch register
        mov \scr_reg, (\flag)
        or qword ptr [\base + REQ_OFF_FLAGS], \scr_reg
    .else
        # Bits 0 through 30: safe to emit direct end
        or qword ptr [\base + REQ_OFF_FLAGS], (\flag)
    .endif
.endm

# ------------------------------------------------------------------------------
# MACRO: CLEAR_REQ_FLAG flag, base=r12, scr_reg=r10
# Clears \flag in REQ_OFF_FLAGS on the specified http_request struct.
#
# Emits a direct 'and' if the sign-extended 32-bit immediate safely matches.
# Otherwise routes through \scr_reg to avoid immediate truncation or sign bugs.
# ------------------------------------------------------------------------------
.macro CLEAR_REQ_FLAG flag, base=r12, scr_reg=r10
    .if ((\flag) >= (1 << 31))
        # Bits 31 through 63: load full 64-bit inverted mask into scratch register
        mov \scr_reg, ~(\flag)
        and qword ptr [\base + REQ_OFF_FLAGS], \scr_reg
    .else
        # Bits 0 through 30: safe to emit direct end
        and qword ptr [\base + REQ_OFF_FLAGS], ~(\flag)
    .endif
.endm

# ------------------------------------------------------------------------------
# MACRO: TEST_REQ_FLAG flag, base=r12, scr_reg=r10
# Tests \flag against REQ_OFF_FLAGS on the specified http_request struct.
#
# Emits a direct 32-bit immediate 'test' if the mask fits in bits 0..30 (positive simm32).
# Routes through \scr_reg for higher bits (>= 31) to bypass x86-64's missing 'test m64, imm64'.
#
# Arguments:
#   flag:    64-bit flag bitmask or expression to test
#   base:    Register pointing to http_request base (defaults to r12)
#   scr_reg: Scratch register for high bits (defaults to r10)
#
# CPU Flags Set:
#   ZF (Zero Flag) is set to 1 if no bits match (use jz)
#   ZF (Zero Flag) is cleared to 0 if any bit matches (use jnz)
#
# Clobbers:
#   \scr_reg (ONLY when flag exceeds bit 30; untouched on low bits)
# ------------------------------------------------------------------------------
.macro TEST_REQ_FLAG flag, base=r12, scr_reg=r10
    .if ((\flag) & ~0x7FFFFFFF)
        # Bits 31 through 63: load full 64-bit inverted mask into scratch register
        mov \scr_reg, (\flag)
        test qword ptr [\base + REQ_OFF_FLAGS], \scr_reg
    .else
        # Bits 0 through 30: safe to emit direct end
        test qword ptr [\base + REQ_OFF_FLAGS], (\flag)
    .endif
.endm

# ------------------------------------------------------------------------------
# MACRO: DEF_HTTP_RESP name, buf_label, buf_len, status=200
# Emits a 16-byte http_response struct.
# ------------------------------------------------------------------------------
.macro DEF_HTTP_RESP name, buf_label, buf_len, status=200
\name:
    .quad \buf_label                    # +0: Pointer to Response buffer
    .long \buf_len                      # +8: Length (32-Bit Integer)
    .word \status                       # +12: Status code (16-Bit Integer; e.g., 200)
    .word 0                             # +14: Padding to 16 bytes
.equ \name\()_len, 16
.endm

# ==============================================================================
# HTTP RESPONSE FLAGS (Bitmask: Bits 0-15)
# ==============================================================================
.equ FLAG_NONE,         0
.equ FLAG_KEEPALIVE,    (1 << 0)   # 1: "Connection: keep-alive", 0: "close"
.equ FLAG_SENDFILE,     (1 << 1)   # body_buf is not a buffer, but a fd!
.equ FLAG_NO_BODY,      (1 << 2)   # 204 No Content, 304 Not Modified, or HEAD-Request
.equ FLAG_CHUNKED,      (1 << 3)   # "Transfer-Encoding: chunked" (no Content-Length; is removed)
.equ FLAG_CORS,         (1 << 4)   # "Access-Control-Allow-Origin: *\r\n"
.equ FLAG_NOCACHE,      (1 << 5)   # "Cache-Control: no-store\r\n"

# ==============================================================================
# CONTENT-TYPE ENUMS (Bits 16-23)
# No string-lookups: Builder finds Header-String via Jump Table!
# ==============================================================================
.equ CT_SHIFT,          16
.equ CT_NONE,           (0 << CT_SHIFT)
.equ CT_HTML,           (1 << CT_SHIFT)   # "Content-Type: text/html; charset=utf-8\r\n"
.equ CT_PLAIN,          (2 << CT_SHIFT)   # "Content-Type: text/plain; charset=utf-8\r\n"
.equ CT_JSON,           (3 << CT_SHIFT)   # "Content-Type: application/json\r\n"
.equ CT_OCTET,          (4 << CT_SHIFT)   # "Content-Type: application/octet-stream\r\n"

# ------------------------------------------------------------------------------
# MACRO: HTTP_ALLOC size=256
# Reserves an aligned scratchpad on the stack and sets rdi as the write head.
# size MUST be a multiple of 16 to preserve ABI stack alignment!
#
# For request:  use size=64
# For response: use size=256
# ------------------------------------------------------------------------------
.macro HTTP_ALLOC size=256
    sub rsp, \size
    mov rdi, rsp
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_DEALLOC size=256
# Reserves an aligned scratchpad on the stack and sets rdi as the write head.
# size MUST be a multiple of 16 to preserve ABI stack alignment!
#
# For request:  use size=64
# For response: use size=256
# ------------------------------------------------------------------------------
.macro HTTP_DEALLOC size=256
    add rsp, \size
    mov rdi, rsp
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_SEND_RESP fd, body_ptr, body_len, alloc_size=256
# Computes header length, binds pointers to sys_writev, calls the sender.
# ------------------------------------------------------------------------------
.macro HTTP_SEND_RESP fd, body_ptr, body_len
    # 1. Compute header length before touching rdi
    mov rdx, rdi
    sub rdx, rsp                        # rdx = header length (bytes written)

    # 2. Setup arguments for http_send_response
    mov rsi, rsp                        # rsi = header buffer
    mov rdi, \fd                        # rdi = client socket fd
    mov rcx, \body_ptr                  # rcx = body pointer
    mov r8, \body_len                   # r8 = body length

    call http_send_response
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE str
# Writes arbitrary ASCII strings directly to [rdi] and advances rdi.
# Clobbers: rsi, rcx
# ------------------------------------------------------------------------------
.macro HTTP_WRITE str
    .pushsection .rodata
.Lhw_\@:
    .ascii "\str"
.Lhw_end_\@:
    .popsection

    LOAD_ADDR rsi, .Lhw_\@
    mov ecx, (.Lhw_end_\@ - .Lhw_\@)
    rep movsb
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE_STATUS_LINE status=200, ver=11
# Generates the status line at compile-time in .rodata and copies it to [rdi].
# Clobbers: rsi, rcx
# ------------------------------------------------------------------------------
.macro HTTP_WRITE_STATUS_LINE status=200, ver=11
    .pushsection .rodata
.Lsl_\@:
    .if \ver == 10
        .ascii "HTTP/1.0 "
    .elseif \ver == 11
        .ascii "HTTP/1.1 "
    .else
        .ascii "HTTP/2 "
    .endif

    .if \status == 201
        .ascii "201 Created\r\n"
    .elseif \status == 204
        .ascii "204 No Content\r\n"
    .elseif \status == 400
        .ascii "400 Bad Request\r\n"
    .elseif \status == 404
        .ascii "404 Not Found\r\n"
    .elseif \status == 500
        .ascii "500 Internal Server Error\r\n"
    .elseif \status == 503
        .ascii "503 Service Unavailable\r\n"
    .else
        .ascii "200 OK\r\n"
    .endif
.Lsl_end_\@:
    .popsection

    LOAD_ADDR rsi, .Lsl_\@
    mov ecx, (.Lsl_end_\@ - .Lsl_\@)
    rep movsb
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE_HEADER_KV key, val
# Formats and writes "<key>: <val>\r\n" directly to [rdi] and advances rdi.
# Clobbers: rsi, rcx
# ------------------------------------------------------------------------------
.macro HTTP_WRITE_HEADER_KV key, val
    .pushsection .rodata
.Lhkv_\@:
    .ascii "\key"
    .ascii ": "
    .ascii "\val"
    .ascii "\r\n"
.Lhkv_end_\@:
    .popsection

    LOAD_ADDR rsi, .Lhkv_\@
    mov ecx, (.Lhkv_end_\@ - .Lhkv_\@)
    rep movsb
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE_CONTENT_LENGTH len
# Writes "Content-Length: <len>\r\n" to [rdi] and advances rdi.
# len can be a constant (e.g. 42) or a register (e.g. r15d).
# Clobbers: rcx
# ------------------------------------------------------------------------------
.macro HTTP_WRITE_CONTENT_LENGTH len
    # 1. Write "Content-" (8 bytes)
    mov rax, 0x2d746e65746e6f43
    mov [rdi], rax
    add rdi, 8

    # 2. Write "Length: " (8 bytes)
    mov rax, 0x203a6874676e654c
    mov [rdi], rax
    add rdi, 8

    # 3. Convert length to ASCII and append (assumes positive length)
    mov rsi, \len
    call itoa

    # 4. Write CRLF
    mov word ptr [rdi], 0x0a0d
    add rdi, 2
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE_HEADER_END
# Appends the final "\r\n" (2 bytes) to terminate the HTTP header block.
# Clobbers: None
# ------------------------------------------------------------------------------
.macro HTTP_WRITE_HEADER_END
    mov word ptr [rdi], 0x0a0d
    add rdi, 2
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_WRITE_BODY fd, body, len, alloc_size=256
# Automatically writes Content-Length, appends \r\n, and dispatches via writev.
#
# Arguments:
#   fd:         Client socket descriptor (e.g. r13)
#   body:       Quoted string literal ("hello") OR pointer to dynamic buffer
#   len:        [Optional] Length of dynamic buffer (omitted for static strings)
#
# Register Safety:
#   Stashes dynamic arguments in r9/r10 across itoa to avoid clobbering.
# ------------------------------------------------------------------------------
.macro HTTP_SEND_BODY fd, body, len
    .ifb \len
        # ======================================================================
        # Branch 1: Static String Literal (Compile-Time Length)
        # ======================================================================
        .pushsection .rodata
    .Lbody_\@:
        .ascii "\body"
    .Lbody_end_\@:
        .equ .Lbody_len_\@, (.Lbody_end_\@ - .Lbody_\@)
        .popsection

        # 1. Write Content-Length: <len>\r\n using compile-time constant
        HTTP_WRITE_CONTENT_LENGTH .Lbody_len_\@

        # 2. Terminate HTTP headers with final \r\n
        HTTP_WRITE_HEADER_END

        # 3. Stream headers + rodata body via writev
        LOAD_ADDR rax, .Lbody_\@
        HTTP_SEND_RESP \fd, rax, .Lbody_len_\@

    .else
        # ======================================================================
        # Branch 2: Dynamic Buffer (Runtime Pointer + Runtime Length)
        # ======================================================================
        # Preserve pointer and length in r9 and r10 across itoa
        mov r9, \body
        mov r10, \len

        # 1. Write Content-Length: <len>\r\n using runtime integer
        HTTP_WRITE_CONTENT_LENGTH r10

        # 2. Terminate HTTP headers with final \r\n
        HTTP_WRITE_HEADER_END

        # 3. Stream headers + dynamic buffer via writev
        HTTP_SEND_RESP \fd, r9, r10
    .endif
.endm

# ------------------------------------------------------------------------------
# MACRO: HTTP_SEND_FILE sock_fd, file_fd, file_size, alloc_size=256
# Writes headers, flushes via sys_write, then streams file via sys_sendfile64.
# ------------------------------------------------------------------------------
.macro HTTP_SEND_FILE sock_fd, file_fd, file_size, alloc_size=256
    mov r9, \file_fd
    mov r10, \file_size

    # 1. Write Content-Length: <file_size>\r\n
    HTTP_WRITE_CONTENT_LENGTH r10
    HTTP_WRITE_HEADER_END

    # 2. itoa is finished; stash sock_fd in r8
    mov r8, \sock_fd

    # 3. Flush headers to client
    mov rdx, rdi
    sub rdx, rsp
    WRITE r8, rsp, rdx
    add rsp, \alloc_size

    # 4. sys_sendfile64(out_fd=r8, in_fd=r9, *offset=NULL, count=r10)
    mov rdi, r8                         # arg1: out_fd (socket)
    mov rsi, r9                         # arg2: in_fd (disk file)
    xor edx, edx                        # arg3: NULL offset (sequential stream)
    # arg4: r10 already holds file_size
    mov eax, 40                         # SYS_SENDFILE
    syscall
.endm

# ==============================================================================
# OPERATIONAL MACROS
# ==============================================================================

# ------------------------------------------------------------------------------
# MACRO: PRINT_STR "string\n"
# Automatically places text into .rodata, saves registers, and writes to stdout.
# Clobbers: None (all modified registers are preserved on stack)
# ------------------------------------------------------------------------------
.macro PRINT_STR str
    .pushsection .rodata
.Lpstr_\@:
    .ascii "\str"
.Lpstr_end_\@:
    .popsection

    # Preserve all registers syscalls or args touch
    push rax
    push rdi
    push rsi
    push rdx
    push rcx
    push r11

    mov eax, SYS_WRITE                   # Syscall 1
    mov edi, 1                           # stdout
    lea rsi, [rip + .Lpstr_\@]           # Pointer to .rodata string
    mov edx, (.Lpstr_end_\@ - .Lpstr_\@) # String length
    syscall

    pop r11
    pop rcx
    pop rdx
    pop rsi
    pop rdi
    pop rax
.endm

# ------------------------------------------------------------------------------
# MACRO: DEF_SOCKADDR_IN name, port, ip1, ip2, ip3, ip4
# Emits a 16-byte sockaddr_in struct into the current section.
# Port is converted to network byte order (Big Endian) at compile time.
#
# Arguments:
#   name:  Label identifier for the struct
#   port:  Port number in host byte order (0 - 65535)
#   ipN:   IPv4 octets (e.g. 127, 0, 0, 1)
#
# Emits:
#   <name>     : struct start label
#   <name>_len : compile-time constant equal to 16
#
# Example:
#   DEF_SOCKADDR_IN local_addr, 8080, 127, 0, 0, 1
# ------------------------------------------------------------------------------
.macro DEF_SOCKADDR_IN name, port, ip1, ip2, ip3, ip4
\name:
    .word 2                                         # AF_INET = 2 (sin_family)
    .byte ((\port >> 8) & 0xFF), (\port & 0xFF)     # sin_port in Big Endian
    .byte \ip1, \ip2, \ip3, \ip4                    # sin_addr (e.g., 127, 0, 0, 1)
    .zero 8                                         # sin_zero (8 byte padding)
.equ \name\()_len, . - \name
.endm

# Loads global label pointer to register.
.macro LOAD_ADDR register, label
    lea \register, [rip + \label]
.endm

# ==============================================================================
# READ-ONLY DATA
# ==============================================================================
.section .rodata
.align 16

DEF_SOCKADDR_IN sockaddr_any, SERVER_PORT, 0, 0, 0, 0

# Macro to generate packed status descriptor entries
.macro STATUS_ENTRY str
    .quad .Lse_\@
    .long (.Lse_end_\@ - .Lse_\@)
    .long 0                             # 4 bytes padding to make each entry 16 bytes
    .pushsection .rodata.str
.Lse_\@:
    .ascii "HTTP/1.1 \str\r\n"
.Lse_end_\@:
    .popsection
.endm

status_lookup_table:
    STATUS_ENTRY "200 OK"
    STATUS_ENTRY "201 Created"
    STATUS_ENTRY "204 No Content"
    STATUS_ENTRY "206 Partial Content"
    STATUS_ENTRY "301 Moved Permanently"
    STATUS_ENTRY "302 Found"
    STATUS_ENTRY "304 Not Modified"
    STATUS_ENTRY "400 Bad Request"
    STATUS_ENTRY "401 Unauthorized"
    STATUS_ENTRY "403 Forbidden"
    STATUS_ENTRY "404 Not Found"
    STATUS_ENTRY "405 Method Not Allowed"
    STATUS_ENTRY "413 Payload Too Large"
    STATUS_ENTRY "415 Unsupported Media Type"
    STATUS_ENTRY "416 Range Not Satisfiable"
    STATUS_ENTRY "429 Too Many Requests"
    STATUS_ENTRY "431 Request Header Fields Too Large"
    STATUS_ENTRY "500 Internal Server Error"
    STATUS_ENTRY "501 Not Implemented"
    STATUS_ENTRY "502 Bad Gateway"
    STATUS_ENTRY "503 Service Unavailable"
    STATUS_ENTRY "504 Gateway Timeout"

# ==============================================================================
# SYSCALL DEFINITIONS
# ==============================================================================
.equ SYS_READ,        0
.equ SYS_WRITE,       1
.equ SYS_PREAD64,    17
.equ SYS_CLOSE,       3
.equ SYS_SENDTO,     44
.equ SYS_FSTAT,       5
.equ SYS_WRITEV,     20
.equ SYS_SENDFILE,   40
.equ SYS_SOCKET,     41
.equ SYS_SHUTDOWN,   48
.equ SYS_BIND,       49
.equ SHUT_RDWR,      2
.equ SYS_LISTEN,     50
.equ SYS_SETSOCKOPT, 54
.equ SYS_FORK,       57
.equ SYS_EXIT,       60
.equ SYS_SCHED_SETAFFINITY, 203

# ==============================================================================
# CORE SYSCALL MACROS
# ==============================================================================

.macro SYS nr
    mov rax, \nr
    syscall
.endm

.macro SYS1 nr, a1
    mov rdi, \a1
    mov rax, \nr
    syscall
.endm

.macro SYS2 nr, a1, a2
    mov rdi, \a1
    mov rsi, \a2
    mov rax, \nr
    syscall
.endm

.macro SYS3 nr, a1, a2, a3
    mov rdi, \a1
    mov rsi, \a2
    mov rdx, \a3
    mov rax, \nr
    syscall
.endm

# ==============================================================================
# CONVENIENCE WRAPPERS
# ==============================================================================
.macro READ fd, buf, count
    SYS3 SYS_READ, \fd, \buf, \count
.endm

.macro WRITE fd, buf, count
    SYS3 SYS_WRITE, \fd, \buf, \count
.endm

.macro WRITEV fd, iov, iovcnt
    SYS3 SYS_WRITEV, \fd, \iov, \iovcnt
.endm

.macro FSTAT fd, stat_buf
    mov edi, \fd
    mov rsi, \stat_buf
    mov rax, SYS_FSTAT
    syscall
.endm

.macro CLOSE fd
    SYS1 SYS_CLOSE, \fd
.endm

# ------------------------------------------------------------------------------
# SETSOCKOPT_REUSEADDR sockfd
# Clobbers: rax, rdi, rsi, rdx, r10, r8, rcx, r11
# ------------------------------------------------------------------------------
.macro SETSOCKOPT_REUSEADDR sockfd
    push 1                              # Value = 1 (enable) on stack
    mov rdi, \sockfd                    # arg1: sockfd
    mov rsi, SOL_SOCKET                 # arg2: level (1)
    mov rdx, SO_REUSEADDR               # arg3: optname (2)
    mov r10, rsp                        # arg4: optval pointer (&1)
    mov r8, 4                           # arg5: optlen (sizeof(int) = 4)
    mov rax, SYS_SETSOCKOPT             # syscall 54
    syscall
    pop r8                              # Restore stack
.endm

# ------------------------------------------------------------------------------
# SETSOCKOPT_REUSEPORT sockfd
# Allows every worker process to bind() the same SERVER_PORT independently.
# Clobbers: rax, rdi, rsi, rdx, r10, r8, rcx, r11
# ------------------------------------------------------------------------------
.macro SETSOCKOPT_REUSEPORT sockfd
    push 1                              # Value = 1 (enable) on stack
    mov rdi, \sockfd                    # arg1: sockfd
    mov rsi, SOL_SOCKET                 # arg2: level (1)
    mov rdx, SO_REUSEPORT               # arg3: optname (15)
    mov r10, rsp                        # arg4: optval pointer (&1)
    mov r8, 4                           # arg5: optlen (sizeof(int) = 4)
    mov rax, SYS_SETSOCKOPT             # syscall 54
    syscall
    pop r8                              # Restore stack
.endm

.macro SOCKET domain, type, protocol
    SYS3 SYS_SOCKET, \domain, \type, \protocol
.endm

# ------------------------------------------------------------------------------
# SETSOCKOPT_SNDTIMEO sockfd, seconds=SEND_TIMEOUT_S
# Bounds blocking writes so one slow client cannot stall a worker forever.
# Clobbers: rax, rdi, rsi, rdx, r8, r10, r11, rcx
# ------------------------------------------------------------------------------
.macro SETSOCKOPT_SNDTIMEO sockfd, seconds=SEND_TIMEOUT_S
    sub rsp, 16
    mov qword ptr [rsp], \seconds       # struct timeval { tv_sec }
    mov qword ptr [rsp + 8], 0          #                  { tv_usec }
    mov rdi, \sockfd
    mov rsi, SOL_SOCKET
    mov rdx, SO_SNDTIMEO
    mov r10, rsp
    mov r8, 16
    mov rax, SYS_SETSOCKOPT
    syscall
    add rsp, 16
.endm

# ------------------------------------------------------------------------------
# SETSOCKOPT_NODELAY sockfd
# Disable Nagle so the header write and the body sendfile leave back-to-back.
# Without this a normal keep-alive client stalls ~40ms per request (Nagle waits
# for the ACK of the header segment; the client waits for its delayed-ACK timer).
# Clobbers: rax, rdi, rsi, rdx, r8, r10, r11
# ------------------------------------------------------------------------------
.macro SETSOCKOPT_NODELAY sockfd
    sub rsp, 16
    mov dword ptr [rsp], TCP_NODELAY
    mov rdi, \sockfd
    mov rsi, IPPROTO_TCP
    mov rdx, TCP_NODELAY
    mov r10, rsp
    mov r8, 4
    mov rax, SYS_SETSOCKOPT
    syscall
    add rsp, 16
.endm

# Use DEF_SOCKADDR_IN to define sockaddr_obj
.macro BIND sockfd, sockaddr_obj
    LOAD_ADDR r8, \sockaddr_obj
    SYS3 SYS_BIND, \sockfd, r8, \sockaddr_obj\()_len
.endm

.macro LISTEN sockfd
    SYS2 SYS_LISTEN, \sockfd, BACKLOG
.endm

.macro FORK
    SYS SYS_FORK
.endm

.macro SCHED_SETAFFINITY pid, cpusetsize, mask
    # sys_sched_setaffinity(pid=0, cpusetsize=128, mask=rsp)
    SYS3 SYS_SCHED_SETAFFINITY, \pid, \cpusetsize, \mask
.endm

.macro EXIT status
    SYS1 SYS_EXIT, \status
.endm

# ==============================================================================
# HTTP MACROS
# ==============================================================================

# ==============================================================================
# HTTP ROUTING ENGINE
# Dispatches incoming requests based on HTTP method and URI path.
# ==============================================================================

.section .text
.global http_init
.global http_start_server
.global http_read_request
.global http_send_response

# ------------------------------------------------------------------------------
# _start: standalone entry point. Uses the built-in static file handler.
# Assemble with `--defsym UHTTP_NO_START=1` to omit it and link uhttp as a
# library into a program that provides its own entry point (e.g. benchmarks).
# ------------------------------------------------------------------------------
.ifndef UHTTP_NO_START
.global _start
_start:
    xor edi, edi                        # handler = NULL -> default file server
    call http_start_server
    # http_start_server never returns
.endif

# ------------------------------------------------------------------------------
# http_start_server(void (*handler)(http_request *req, char *wire, int fd))
# Stores an optional route handler and enters the worker/accept loop.
# A NULL handler selects the built-in zero-copy file server.
# ------------------------------------------------------------------------------
http_start_server:
    mov [rip + handler_fn], rdi
    jmp http_init

# ------------------------------------------------------------------------------
# http_init: fork WORKER_CORES processes, pin each to a core, then serve.
# ------------------------------------------------------------------------------
http_init:
    xor r14d, r14d                      # r14 = current core index

.Lfork_workers:
    # If we already reached the last core, parent becomes that worker
    cmp r14d, WORKER_CORES - 1
    jge .Lworker_init

    FORK                               # Syscall 57
    test rax, rax
    jz .Lworker_init                   # Child runs as worker r14

    # Parent advances to next core and continues spawning
    inc r14d
    jmp .Lfork_workers

.Lworker_init:
    # 1. Pin worker process to CPU core r14 (128-byte cpu_set_t on stack)
    sub rsp, 128
    xor eax, eax
    mov ecx, 16
    mov rdi, rsp
    rep stosq
    bts [rsp], r14
    SCHED_SETAFFINITY 0, 128, rsp
    add rsp, 128

    # 2. Worker runs its own private socket + accept loop
    jmp worker_event_loop

# ------------------------------------------------------------------------------
# worker_event_loop: per-worker io_uring event loop.
#
# Each worker owns its own ring (created after fork) and its own listener bound
# with SO_REUSEPORT. Accept, recv and a periodic idle-reap timer are all
# submitted as SQEs; the worker blocks in io_uring_enter until a CQE lands.
# There is no readiness polling and no epoll.
#
# One connection per request slot. Keep-alive connections stay armed until the
# peer closes, sends "Connection: close", or idles past KEEPALIVE_TIMEOUT_MS.
# Requests already pipelined into a slot's buffer are served back-to-back.
#
# Persistent registers:
#   r12 = listening socket fd
# ------------------------------------------------------------------------------
worker_event_loop:
    # Listening socket is non-blocking; accept is issued through the ring.
    SOCKET AF_INET, (SOCK_STREAM | SOCK_NONBLOCK), 0
    mov r12, rax
    test rax, rax
    js .Lexit_worker
    mov [rip + worker_lfd], r12

    # Allow immediate rebinding in TIME_WAIT and N-way bind across workers
    SETSOCKOPT_REUSEADDR r12
    SETSOCKOPT_REUSEPORT r12

    # Bind & listen to 0.0.0.0:SERVER_PORT
    BIND r12, sockaddr_any
    test rax, rax
    js .Lexit_worker
    LISTEN r12
    test rax, rax
    js .Lexit_worker

    # Bring up this worker's io_uring instance (SQ ring, CQ ring, SQE array)
    # and a periodic timerfd for idle-connection reaping.
    call ring_setup
    test rax, rax
    js .Lexit_worker
    call ring_timer_init
    test rax, rax
    js .Lexit_worker

    # Prime the loop: one accept and one idle-reap timer read in flight.
    call ring_arm_accept
    call ring_arm_timer

.Lring_loop:
    call ring_submit_wait              # publish SQEs, block for at least one CQE
    call ring_process_cqes             # drain every ready completion
    jmp .Lring_loop

.Lexit_worker:
    EXIT 1

# ------------------------------------------------------------------------------
# ring_setup: io_uring_setup + three mmaps (SQ ring, CQ ring, SQE array).
# Resolves the head/tail/mask/array/cqes pointers into the ring_* globals.
# Out: rax = 0 on success, -1 on failure.
#
# io_uring_params field offsets (120 bytes):
#   0 sq_entries  4 cq_entries  ...  40 sq_off.head  44 tail  48 ring_mask
#   64 sq_off.array  80 cq_off.head  84 tail  88 ring_mask  100 cq_off.cqes
# ------------------------------------------------------------------------------
ring_setup:
    push rbx
    push r12
    push r13
    push r14
    push r15
    sub rsp, 128                       # struct io_uring_params

    mov rdi, rsp
    xor eax, eax
    mov ecx, 16
    rep stosq

    mov dword ptr [rsp + 8], RING_SETUP_FLAGS
    mov edi, RING_ENTRIES
    mov rsi, rsp
    mov rax, SYS_IO_URING_SETUP
    syscall
    test rax, rax
    js .Lring_setup_fail
    mov r12, rax
    mov [rip + ring_fd], rax

    # ---- mmap SQ ring: sq_off.array + sq_entries * 4 bytes ----
    mov eax, [rsp + 64]
    mov ecx, [rsp + 0]
    shl ecx, 2
    add eax, ecx
    mov r13d, eax
    xor edi, edi
    mov esi, r13d
    mov edx, PROT_READ_WRITE
    mov r10d, MAP_SHARED_POPULATE
    mov r8, r12
    xor r9d, r9d                       # IORING_OFF_SQ_RING
    mov rax, SYS_MMAP
    syscall
    test rax, rax
    js .Lring_setup_fail
    mov r13, rax                       # sq base

    # ---- mmap CQ ring: cq_off.cqes + cq_entries * 16 bytes ----
    mov eax, [rsp + 100]
    mov ecx, [rsp + 4]
    shl ecx, 4
    add eax, ecx
    mov r14d, eax
    xor edi, edi
    mov esi, r14d
    mov edx, PROT_READ_WRITE
    mov r10d, MAP_SHARED_POPULATE
    mov r8, r12
    mov r9d, IORING_OFF_CQ_RING
    mov rax, SYS_MMAP
    syscall
    test rax, rax
    js .Lring_setup_fail
    mov r14, rax                       # cq base

    # ---- mmap SQE array: sq_entries * 64 bytes ----
    mov eax, [rsp + 0]
    shl eax, 6
    mov r15d, eax
    xor edi, edi
    mov esi, r15d
    mov edx, PROT_READ_WRITE
    mov r10d, MAP_SHARED_POPULATE
    mov r8, r12
    mov r9d, IORING_OFF_SQES
    mov rax, SYS_MMAP
    syscall
    test rax, rax
    js .Lring_setup_fail
    mov [rip + ring_sqes], rax

    # ---- Resolve SQ ring pointers ----
    mov eax, [rsp + 40]
    lea rax, [r13 + rax]
    mov [rip + ring_sq_head], rax
    mov eax, [rsp + 44]
    lea rax, [r13 + rax]
    mov [rip + ring_sq_tail], rax
    mov eax, [rsp + 48]
    mov eax, [r13 + rax]
    mov [rip + ring_sq_mask], rax
    mov eax, [rsp + 64]
    lea rax, [r13 + rax]
    mov [rip + ring_sq_array], rax

    # ---- Resolve CQ ring pointers ----
    mov eax, [rsp + 80]
    lea rax, [r14 + rax]
    mov [rip + ring_cq_head], rax
    mov eax, [rsp + 84]
    lea rax, [r14 + rax]
    mov [rip + ring_cq_tail], rax
    mov eax, [rsp + 88]
    mov eax, [r14 + rax]
    mov [rip + ring_cq_mask], rax
    mov eax, [rsp + 100]
    lea rax, [r14 + rax]
    mov [rip + ring_cqes], rax

    add rsp, 128
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    xor eax, eax
    ret

.Lring_setup_fail:
    add rsp, 128
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    mov rax, -1
    ret

# ------------------------------------------------------------------------------
# ring_get_sqe -> rcx = pointer to a zeroed SQE, indexed into the SQ array.
# Clobbers: rax, rdx, r8, rcx, xmm0.
# ------------------------------------------------------------------------------
ring_get_sqe:
    mov rax, [rip + ring_local_tail]
    mov rdx, rax
    and edx, [rip + ring_sq_mask]      # idx = tail & mask
    mov rcx, rdx
    shl rcx, 6                         # idx * sizeof(struct io_uring_sqe)
    add rcx, [rip + ring_sqes]
    mov r8, [rip + ring_sq_array]
    mov [r8 + rdx*4], edx              # sq.array[idx] = idx

    pxor xmm0, xmm0
    movdqu [rcx], xmm0
    movdqu [rcx + 16], xmm0
    movdqu [rcx + 32], xmm0
    movdqu [rcx + 48], xmm0

    inc qword ptr [rip + ring_local_tail]
    inc qword ptr [rip + ring_sq_pending]
    ret

# ------------------------------------------------------------------------------
# ring_submit_wait: publish the SQ tail and block until at least one CQE.
# ------------------------------------------------------------------------------
ring_submit_wait:
    mov rax, [rip + ring_local_tail]
    mfence                             # SQE writes visible before tail store
    mov r8, [rip + ring_sq_tail]
    mov [r8], eax

    mov rdi, [rip + ring_fd]
    mov rsi, [rip + ring_sq_pending]
    mov edx, 1                         # min_complete
    mov r10d, IORING_ENTER_GETEVENTS
    xor r8d, r8d
    xor r9d, r9d
    mov rax, SYS_IO_URING_ENTER
    syscall
    mov qword ptr [rip + ring_sq_pending], 0
    ret

# ------------------------------------------------------------------------------
# ring_arm_accept: submit one ACCEPT SQE on this worker's listener.
# ------------------------------------------------------------------------------
ring_arm_accept:
    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_ACCEPT
    LOAD_ADDR rax, worker_lfd
    mov eax, [rax]
    mov [rcx + 4], eax                 # sqe.fd = listener
    mov qword ptr [rcx + 32], RING_OP_ACCEPT
    ret

# ------------------------------------------------------------------------------
# ring_arm_recv(slot=edi): submit a RECV SQE for the slot's free buffer space.
# ------------------------------------------------------------------------------
ring_arm_recv:
    push rbx
    push r12
    mov r12d, edi

    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_RECV

    # sqe.fd = the slot request struct's client fd
    mov rax, r12
    shl rax, 6
    LOAD_ADDR rdx, req_structs
    mov eax, [rdx + rax + REQ_OFF_CLIENT_FD]
    mov [rcx + 4], eax

    # sqe.addr = wire buffer + bytes already buffered
    mov rax, r12
    shl rax, 11
    LOAD_ADDR rdx, req_buffers
    add rdx, rax
    LOAD_ADDR r8, conn_len
    movzx r9d, word ptr [r8 + r12*2]
    add rdx, r9
    mov [rcx + 16], rdx

    # sqe.len = remaining buffer space
    mov eax, MAX_REQUEST_SIZE
    sub eax, r9d
    mov [rcx + 24], eax

    mov rax, r12
    shl rax, 8
    or rax, RING_OP_RECV
    mov [rcx + 32], rax

    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# ring_timer_init: create a periodic timerfd for idle-connection reaping.
# Out: rax = 0 on success, -1 on failure.
# ------------------------------------------------------------------------------
ring_timer_init:
    push rbx

    mov edi, CLOCK_MONOTONIC
    mov esi, TFD_NONBLOCK
    mov rax, SYS_TIMERFD_CREATE
    syscall
    test rax, rax
    js .Lti_fail
    mov rbx, rax
    mov [rip + ring_tfd], rbx

    # struct itimerspec { it_interval{sec,nsec}, it_value{sec,nsec} }
    sub rsp, 32
    mov qword ptr [rsp + 0], (KEEPALIVE_TIMEOUT_MS / 1000)
    mov qword ptr [rsp + 8], ((KEEPALIVE_TIMEOUT_MS % 1000) * 1000000)
    mov qword ptr [rsp + 16], (KEEPALIVE_TIMEOUT_MS / 1000)
    mov qword ptr [rsp + 24], ((KEEPALIVE_TIMEOUT_MS % 1000) * 1000000)

    mov edi, ebx
    xor esi, esi                       # flags = 0 (relative)
    mov rdx, rsp                       # new_value
    xor r10d, r10d                     # old_value = NULL
    mov rax, SYS_TIMERFD_SETTIME
    syscall
    add rsp, 32

    xor eax, eax
    pop rbx
    ret

.Lti_fail:
    mov rax, -1
    pop rbx
    ret

# ------------------------------------------------------------------------------
# ring_arm_timer: arm a READ on the timerfd so its expirations post a CQE.
# ------------------------------------------------------------------------------
ring_arm_timer:
    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_READ
    mov rax, [rip + ring_tfd]
    mov [rcx + 4], eax                 # sqe.fd = timerfd
    LOAD_ADDR rax, ring_timer_buf
    mov [rcx + 16], rax                # sqe.addr = 8-byte expiration buffer
    mov dword ptr [rcx + 24], 8        # sqe.len
    mov qword ptr [rcx + 32], RING_OP_TIMER
    ret

# ------------------------------------------------------------------------------
# ring_submit_close_file(fd=edi): submit an async close for a file descriptor.
# The completion is tagged RING_OP_CLOSE and ignored.
# ------------------------------------------------------------------------------
ring_submit_close_file:
    push rbx
    mov ebx, edi
    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_CLOSE
    mov byte ptr [rcx + 1], IOSQE_CQE_SKIP_SUCCESS
    mov [rcx + 4], ebx
    mov qword ptr [rcx + 32], RING_OP_CLOSE
    pop rbx
    ret

# ------------------------------------------------------------------------------
# async_submit_send(slot=rdi, buf=rsi, len=rdx)
# Sends on the slot's client socket; MSG_NOSIGNAL avoids killing the worker.
# ------------------------------------------------------------------------------
async_submit_send:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi
    LOAD_ADDR rax, slot_coalesce_cnt
    mov qword ptr [rax + r12*8], 0
    mov r13, rsi
    mov r14, rdx
    mov rax, r12
    shl rax, 6
    LOAD_ADDR r15, req_structs
    mov r15d, [r15 + rax + REQ_OFF_CLIENT_FD]

    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_SEND
    mov [rcx + 4], r15d
    mov qword ptr [rcx + 8], 0
    mov [rcx + 16], r13              # sqe.addr = response buffer
    mov [rcx + 24], r14d             # sqe.len
    mov dword ptr [rcx + 28], MSG_NOSIGNAL
    mov rax, r12
    shl rax, 8
    or rax, RING_OP_SEND
    mov [rcx + 32], rax

    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# async_start_response(slot=rdi, req=rsi, wire=rdx, consumed=rcx)
# Begins the asynchronous static-file response: submits OPENAT and records
# per-slot response state. Returns with the slot active; the CQ handlers drive
# fstat, pread64, SEND and CLOSE.
# ------------------------------------------------------------------------------
async_start_response:
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi
    mov r13, rsi
    mov r14, rdx
    mov r15, rcx

    LOAD_ADDR rax, slot_resp_consumed
    mov [rax + r12*8], r15

    xor ebx, ebx
    mov rax, [r13 + REQ_OFF_FLAGS]
    test rax, REQ_F_CLOSE
    jnz .Lasr_no_keep
    test rax, REQ_F_KEEPALIVE
    jz .Lasr_no_keep
    mov ebx, RESP_F_KEEPALIVE
.Lasr_no_keep:
    or ebx, RESP_F_ACTIVE
    LOAD_ADDR rax, slot_resp_flags
    mov [rax + r12*8], rbx
    LOAD_ADDR rax, slot_resp_fd
    mov qword ptr [rax + r12*8], -1
    LOAD_ADDR rax, slot_resp_size
    mov qword ptr [rax + r12*8], -1
    LOAD_ADDR rax, slot_resp_hdr_len
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_body_len
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_sent
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_file_off
    mov qword ptr [rax + r12*8], 0

    movzx eax, word ptr [r13 + REQ_OFF_URI_OFF]
    lea rbx, [r14 + rax]
    movzx ecx, word ptr [r13 + REQ_OFF_URI_LEN]
    mov byte ptr [rbx + rcx], 0

    # IORING_OP_OPENAT(AT_FDCWD, path, O_RDONLY)
    call ring_get_sqe
    mov byte ptr [rcx + 0], IORING_OP_OPENAT
    mov dword ptr [rcx + 4], AT_FDCWD
    mov [rcx + 16], rbx
    mov dword ptr [rcx + 24], 0
    mov dword ptr [rcx + 28], 0
    mov rax, r12
    shl rax, 8
    or rax, RING_OP_OPEN
    mov [rcx + 32], rax

    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# async_maybe_send(slot=rdi): called once OPENAT and fstat have completed.
# Builds the response header, reads the first body chunk, or sends a 404.
# ------------------------------------------------------------------------------
async_maybe_send:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi
    LOAD_ADDR rax, slot_resp_flags
    mov r13, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_fd
    mov r14, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_size
    mov r15, [rax + r12*8]

    test r14, r14
    js .Lams_not_found
    test r15, r15
    js .Lams_not_found

    LOAD_ADDR rbp, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add rbp, rax
    mov rdi, rbp
    HTTP_WRITE_STATUS_LINE 200, 11
    HTTP_WRITE_HEADER_KV "Server", "uhttp"
    test r13, RESP_F_KEEPALIVE
    jz .Lams_hdr_close
    HTTP_WRITE_HEADER_KV "Connection", "keep-alive"
    jmp .Lams_hdr_ct
.Lams_hdr_close:
    HTTP_WRITE_HEADER_KV "Connection", "close"
.Lams_hdr_ct:
    HTTP_WRITE_HEADER_KV "Content-Type", "text/plain"
    mov rsi, r15
    HTTP_WRITE_CONTENT_LENGTH rsi
    HTTP_WRITE_HEADER_END

    sub rdi, rbp                     # rdi = header length
    LOAD_ADDR rax, slot_resp_hdr_len
    mov [rax + r12*8], rdi
    LOAD_ADDR rax, slot_resp_body_len
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_sent
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_file_off
    mov qword ptr [rax + r12*8], 0

    test r15, r15
    jz .Lams_send_header_only

    mov rax, RESP_BUF_SIZE
    sub rax, rdi
    cmp rax, r15
    jbe .Lams_want_ok
    mov rax, r15
.Lams_want_ok:
    mov rbx, rdi                     # preserve header length
    mov rdi, r14                     # fd
    lea rsi, [rbp + rbx]             # read body right after the header
    mov rdx, rax                     # count
    xor r10d, r10d                   # offset 0
    mov eax, SYS_PREAD64
    syscall
    test rax, rax
    jle .Lams_read_fail
    LOAD_ADDR rdx, slot_resp_body_len
    mov [rdx + r12*8], rax
    LOAD_ADDR rdx, slot_resp_sent
    mov qword ptr [rdx + r12*8], 0
    mov rsi, rbp
    mov rdx, rbx
    add rdx, rax                     # header + body length
    mov rdi, r12
    call async_try_send
    jmp .Lams_return

.Lams_read_fail:
    mov rdi, r12
    call async_abort
    jmp .Lams_return

.Lams_send_header_only:
    mov rsi, rbp
    mov rdx, rdi
    mov rdi, r12
    call async_try_send
    jmp .Lams_return

.Lams_not_found:
    test r14, r14
    js .Lams_nf_noclose
    mov edi, r14d
    call ring_submit_close_file
.Lams_nf_noclose:
    LOAD_ADDR rbp, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add rbp, rax
    mov rdi, rbp
    HTTP_WRITE_STATUS_LINE 404, 11
    test r13, RESP_F_KEEPALIVE
    jz .Lams_404_close
    HTTP_WRITE_HEADER_KV "Connection", "keep-alive"
    jmp .Lams_404_cl
.Lams_404_close:
    HTTP_WRITE_HEADER_KV "Connection", "close"
.Lams_404_cl:
    HTTP_WRITE_CONTENT_LENGTH 14
    HTTP_WRITE_HEADER_END
    HTTP_WRITE "404 Not Found\n"

    sub rdi, rbp
    LOAD_ADDR rax, slot_resp_hdr_len
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_body_len
    mov [rax + r12*8], rdi
    LOAD_ADDR rax, slot_resp_sent
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_file_off
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_fd
    mov qword ptr [rax + r12*8], -1

    mov rsi, rbp
    mov rdx, rdi
    mov rdi, r12
    call async_try_send

.Lams_return:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# ------------------------------------------------------------------------------
# async_finish_response(slot=rdi): current response is fully sent.
# ------------------------------------------------------------------------------
async_finish_response:
    push r12
    push r13
    mov r12, rdi
    LOAD_ADDR rax, slot_resp_flags
    mov rdx, [rax + r12*8]
    test rdx, RESP_F_KEEPALIVE
    jz .Lafr_close_socket
    mov qword ptr [rax + r12*8], 0

    LOAD_ADDR rax, slot_resp_consumed
    mov rdx, [rax + r12*8]
    LOAD_ADDR rax, conn_len
    movzx r13d, word ptr [rax + r12*2]
    sub r13d, edx
    mov rax, r12
    shl rax, 11
    LOAD_ADDR rdi, req_buffers
    add rdi, rax
    lea rsi, [rdi + rdx]
    mov ecx, r13d
    rep movsb
    LOAD_ADDR rax, conn_len
    mov word ptr [rax + r12*2], r13w

    mov rdi, r12
    call process_pipeline
    cmp eax, 1
    jne .Lafr_done
    mov rdi, r12
    call ring_arm_recv
    jmp .Lafr_done

.Lafr_close_socket:
    mov qword ptr [rax + r12*8], 0
    mov rdi, r12
    call conn_close

.Lafr_done:
    pop r13
    pop r12
    ret

# ------------------------------------------------------------------------------
# async_chunk_done(slot=rdi): current SEND chunk is fully sent.
# Advances the file offset, reads and sends the next chunk, or finishes.
# ------------------------------------------------------------------------------
async_chunk_done:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi

    LOAD_ADDR rax, slot_resp_body_len
    mov r13, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_file_off
    mov r14, [rax + r12*8]
    add r14, r13
    mov [rax + r12*8], r14

    LOAD_ADDR rax, slot_resp_fd
    mov r15, [rax + r12*8]
    test r15, r15
    js .Lacd_finish

    LOAD_ADDR rax, slot_resp_size
    mov rbx, [rax + r12*8]
    cmp r14, rbx
    jae .Lacd_close_file

    mov rdx, rbx
    sub rdx, r14
    cmp rdx, RESP_BUF_SIZE
    jbe .Lacd_len_ok
    mov edx, RESP_BUF_SIZE
.Lacd_len_ok:
    mov rdi, r15
    LOAD_ADDR rsi, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add rsi, rax
    mov r10, r14
    mov eax, SYS_PREAD64
    syscall
    test rax, rax
    jle .Lacd_abort

    LOAD_ADDR rcx, slot_resp_hdr_len
    mov qword ptr [rcx + r12*8], 0
    LOAD_ADDR rcx, slot_resp_body_len
    mov [rcx + r12*8], rax
    LOAD_ADDR rcx, slot_resp_sent
    mov qword ptr [rcx + r12*8], 0

    mov rdx, rax
    mov rdi, r12
    LOAD_ADDR rsi, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add rsi, rax
    call async_submit_send
    jmp .Lacd_done

.Lacd_close_file:
    mov edi, r15d
    call ring_submit_close_file
    LOAD_ADDR rax, slot_resp_fd
    mov qword ptr [rax + r12*8], -1

.Lacd_finish:
    mov rdi, r12
    call async_finish_response
    jmp .Lacd_done

.Lacd_abort:
    mov rdi, r12
    call async_abort

.Lacd_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# ------------------------------------------------------------------------------
# slot_next_complete(slot=rdi) -> eax = 1 if a complete next request is buffered.
# Parses the next request in place into the slot's request struct.
# ------------------------------------------------------------------------------
slot_next_complete:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi
    LOAD_ADDR rax, conn_len
    movzx r14d, word ptr [rax + r12*2]
    LOAD_ADDR rax, slot_resp_consumed
    mov r15d, [rax + r12*8]
    sub r14d, r15d
    cmp r14d, 4
    jb .Lsnc_no
    mov rax, r12
    shl rax, 11
    LOAD_ADDR r13, req_buffers
    add r13, rax
    add r13, r15
    lea rdx, [r13 + r14 - 4]
    mov rsi, r13
.Lsnc_scan:
    cmp rsi, rdx
    ja .Lsnc_no
    cmp dword ptr [rsi], 0x0a0d0a0d
    je .Lsnc_found
    inc rsi
    jmp .Lsnc_scan
.Lsnc_found:
    mov rbx, r12
    shl rbx, 6
    LOAD_ADDR rax, req_structs
    add rbx, rax
    mov ecx, [rbx + REQ_OFF_CLIENT_FD]
    mov rdi, rbx
    mov rsi, r13
    mov rdx, r14
    call http_parse_request
    mov rcx, REQ_F_ERR_MASK
    test rax, rcx
    jnz .Lsnc_no
    movzx eax, word ptr [rbx + REQ_OFF_BODY_OFF]
    mov edx, [rbx + REQ_OFF_BODY_LEN]
    add rax, rdx
    test rax, rax
    jz .Lsnc_no
    cmp rax, MAX_REQUEST_SIZE
    ja .Lsnc_no
    cmp rax, r14
    ja .Lsnc_no
    mov eax, 1
    jmp .Lsnc_done
.Lsnc_no:
    xor eax, eax
.Lsnc_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# async_try_send(slot=rdi): attempt the pending response chunk synchronously.
# A full send finishes immediately; partial/EAGAIN falls back to the ring.
# ------------------------------------------------------------------------------
async_try_send:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi

    LOAD_ADDR rax, slot_resp_hdr_len
    mov rbx, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_body_len
    add rbx, [rax + r12*8]             # total bytes in current chunk
    LOAD_ADDR rax, slot_resp_sent
    mov r13, [rax + r12*8]             # bytes already sent
    cmp r13, rbx
    jae .Lats_chunk_done

    LOAD_ADDR r14, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add r14, rax

    # Coalesce adjacent pipelined responses with MSG_MORE up to 16 at a time.
    # Coalesce adjacent pipelined responses with MSG_MORE up to 16 at a time.
    # A lone response (no complete next request buffered) keeps the async ring
    # send, so keep-alive p1 stays on the pre-coalescing path. The final
    # response of a coalesced batch flushes synchronously without MSG_MORE.
    LOAD_ADDR rax, conn_len
    movzx eax, word ptr [rax + r12*2]
    LOAD_ADDR rcx, slot_resp_consumed
    cmp eax, [rcx + r12*8]
    jbe .Lats_no_next
    mov rdi, r12
    call slot_next_complete
    test eax, eax
    jz .Lats_no_next
    LOAD_ADDR rcx, slot_coalesce_cnt
    mov rax, [rcx + r12*8]
    cmp rax, 15
    jae .Lats_flush_sync
    inc rax
    mov [rcx + r12*8], rax
    mov r10d, (MSG_NOSIGNAL | MSG_DONTWAIT | MSG_MORE)
    jmp .Lats_sync_send

.Lats_no_next:
    LOAD_ADDR rcx, slot_coalesce_cnt
    cmp qword ptr [rcx + r12*8], 0
    je .Lats_async_plain
.Lats_flush_sync:
    LOAD_ADDR rcx, slot_coalesce_cnt
    mov qword ptr [rcx + r12*8], 0
    mov r10d, (MSG_NOSIGNAL | MSG_DONTWAIT)

.Lats_sync_send:
    mov rax, r12
    shl rax, 6
    LOAD_ADDR r15, req_structs
    mov edi, [r15 + rax + REQ_OFF_CLIENT_FD]
    lea rsi, [r14 + r13]
    mov rdx, rbx
    sub rdx, r13
    xor r8d, r8d
    xor r9d, r9d
    mov eax, SYS_SENDTO
    syscall
    test rax, rax
    jle .Lats_send_err

    add r13, rax
    LOAD_ADDR rcx, slot_resp_sent
    mov [rcx + r12*8], r13
    cmp r13, rbx
    jae .Lats_chunk_done
    jmp .Lats_async

.Lats_async_plain:
    lea rsi, [r14 + r13]
    mov rdx, rbx
    sub rdx, r13
    mov rdi, r12
    call async_submit_send
    jmp .Lats_done

.Lats_chunk_done:
    mov rdi, r12
    call async_chunk_done
    jmp .Lats_done

.Lats_send_err:
    cmp eax, -11                       # -EAGAIN: hand the rest to the ring
    je .Lats_async
    mov rdi, r12
    call async_abort
    jmp .Lats_done

.Lats_async:
    lea rsi, [r14 + r13]
    mov rdx, rbx
    sub rdx, r13
    mov rdi, r12
    call async_submit_send

.Lats_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# ------------------------------------------------------------------------------
# async_abort(slot=rdi): tear down a response whose pread or SEND failed.
# ------------------------------------------------------------------------------
async_abort:
    push r12
    mov r12, rdi
    LOAD_ADDR rax, slot_resp_fd
    mov rdi, [rax + r12*8]
    test rdi, rdi
    js .Laa_no_file
    call ring_submit_close_file
    LOAD_ADDR rax, slot_resp_fd
    mov qword ptr [rax + r12*8], -1
.Laa_no_file:
    LOAD_ADDR rax, slot_resp_flags
    mov qword ptr [rax + r12*8], 0
    mov rdi, r12
    call conn_close
    pop r12
    ret

# ------------------------------------------------------------------------------
# CQE handlers for the async static-file state machine.
# ------------------------------------------------------------------------------
async_open_cqe:
    push r12
    push r13
    mov r12, rdi
    movsxd r13, esi
    LOAD_ADDR rax, slot_resp_fd
    mov [rax + r12*8], r13
    test r13, r13
    js .Laoc_open_failed
    mov rax, r12
    shl rax, 8
    LOAD_ADDR rsi, slot_statbuf
    add rsi, rax
    mov edi, r13d
    mov eax, SYS_FSTAT
    syscall
    test eax, eax
    js .Laoc_open_failed
    mov rax, r12
    shl rax, 8
    LOAD_ADDR rdx, slot_statbuf
    mov r13, [rdx + rax + 48]        # struct stat.st_size
    jmp .Laoc_store_size
.Laoc_open_failed:
    mov r13, -1
.Laoc_store_size:
    LOAD_ADDR rax, slot_resp_size
    mov [rax + r12*8], r13
    mov rdi, r12
    call async_maybe_send
    pop r13
    pop r12
    ret

async_send_cqe:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi
    movsxd r13, esi
    test r13, r13
    jz .Lasc_abort
    js .Lasc_send_err

    LOAD_ADDR rax, slot_resp_sent
    mov r14, [rax + r12*8]
    add r14, r13
    mov [rax + r12*8], r14
    LOAD_ADDR rax, slot_resp_hdr_len
    mov rbx, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_body_len
    add rbx, [rax + r12*8]
    cmp r14, rbx
    jb .Lasc_resend

    mov rdi, r12
    call async_chunk_done
    jmp .Lasc_done

.Lasc_send_err:
    cmp r13d, -11                    # -EAGAIN: retry the same chunk
    jne .Lasc_abort
    LOAD_ADDR rax, slot_resp_sent
    mov r14, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_hdr_len
    mov rbx, [rax + r12*8]
    LOAD_ADDR rax, slot_resp_body_len
    add rbx, [rax + r12*8]
.Lasc_resend:
    mov rdx, rbx
    sub rdx, r14
    LOAD_ADDR rsi, slot_resp_buf
    mov rax, r12
    shl rax, 11
    add rsi, rax
    add rsi, r14
    mov rdi, r12
    call async_submit_send
    jmp .Lasc_done

.Lasc_abort:
    mov rdi, r12
    call async_abort
.Lasc_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# ------------------------------------------------------------------------------
# ring_new_conn(fd=edi): claim a slot, configure the socket and arm RECV.
# ------------------------------------------------------------------------------
ring_new_conn:
    push rbx
    push r12
    push r13
    mov r13d, edi

    call claim_slot
    cmp rax, -1
    je .Lrnc_busy
    mov r12, rax

    mov rax, r12
    shl rax, 6
    LOAD_ADDR rdx, req_structs
    add rdx, rax
    mov [rdx + REQ_OFF_CLIENT_FD], r13d

    LOAD_ADDR rax, conn_len
    mov word ptr [rax + r12*2], 0
    LOAD_ADDR rax, slot_resp_flags
    mov qword ptr [rax + r12*8], 0
    LOAD_ADDR rax, slot_resp_fd
    mov qword ptr [rax + r12*8], -1
    LOAD_ADDR rax, slot_coalesce_cnt
    mov qword ptr [rax + r12*8], 0

    SETSOCKOPT_SNDTIMEO r13
    SETSOCKOPT_NODELAY r13

    mov rdi, r12
    call ring_arm_recv
    pop r13
    pop r12
    pop rbx
    ret

.Lrnc_busy:
    CLOSE r13
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# ring_process_cqes: drain the completion queue and dispatch by opcode.
# After a RECV that keeps the connection alive the slot is re-armed; a full
# buffer with no complete request is closed, mirroring the old read loop.
# ------------------------------------------------------------------------------
ring_process_cqes:
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r15, [rip + local_cq_head]

.Lcq_reload:
    mov rax, [rip + ring_cq_tail]
    mov r14d, [rax]                    # cq.tail, published by the kernel

.Lcq_loop:
    cmp r15, r14
    jae .Lcq_publish

    # rbx = &cqes[head & cq_mask]
    mov rbx, r15
    and ebx, [rip + ring_cq_mask]
    shl rbx, 4
    add rbx, [rip + ring_cqes]
    mov r12, [rbx]                     # user_data = op | (slot << 8)
    mov r13d, [rbx + 8]                # res
    inc r15

    mov rax, r12
    and eax, 0xff
    cmp eax, RING_OP_ACCEPT
    je .Lcq_accept
    cmp eax, RING_OP_RECV
    je .Lcq_recv
    cmp eax, RING_OP_OPEN
    je .Lcq_open
    cmp eax, RING_OP_SEND
    je .Lcq_send
    cmp eax, RING_OP_TIMER
    je .Lcq_timer
    # RING_OP_CLOSE and unknown tags have no work to do.
    jmp .Lcq_loop

.Lcq_timer:
    call close_idle_connections
    call ring_arm_timer
    jmp .Lcq_loop

.Lcq_open:
    mov rdi, r12
    shr rdi, 8
    mov esi, r13d
    call async_open_cqe
    jmp .Lcq_loop

.Lcq_send:
    mov rdi, r12
    shr rdi, 8
    mov esi, r13d
    call async_send_cqe
    jmp .Lcq_loop

.Lcq_accept:
    test r13d, r13d
    js .Lcq_accept_rearm
    mov edi, r13d
    call ring_new_conn
.Lcq_accept_rearm:
    call ring_arm_accept
    jmp .Lcq_loop

.Lcq_recv:
    mov rdi, r12
    shr rdi, 8                         # slot
    test r13d, r13d
    jle .Lcq_recv_close

    LOAD_ADDR rax, conn_len
    add word ptr [rax + rdi*2], r13w   # buffered += bytes
    call process_pipeline              # eax = 1 keep, 2 async, 0 closed
    test eax, eax
    jz .Lcq_loop
    cmp eax, 2
    je .Lcq_loop                       # response owns the slot until SEND completes

    # Re-arm unless the buffer is full with no complete request (overflow).
    mov rdi, r12
    shr rdi, 8
    LOAD_ADDR rax, conn_len
    movzx eax, word ptr [rax + rdi*2]
    cmp eax, MAX_REQUEST_SIZE
    jae .Lcq_recv_close
    call ring_arm_recv
    jmp .Lcq_loop

.Lcq_recv_close:
    call conn_close
    jmp .Lcq_loop

.Lcq_publish:
    mov rax, [rip + ring_cq_head]
    mov [rax], r15d
    mov [rip + local_cq_head], r15
    # Re-check for completions that arrived while draining.
    mov rax, [rip + ring_cq_tail]
    mov eax, [rax]
    cmp r15d, eax
    jb .Lcq_reload

    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# process_pipeline(slot=rdi) -> eax (1 keep, 0 closed)
# Parses and serves every complete request currently buffered for the slot.
# ------------------------------------------------------------------------------
process_pipeline:
    push rbx
    push r12
    push r13
    push r14
    push r15
    sub rsp, 16

    mov r12, rdi                       # slot
    mov rax, r12
    call get_slot_ptrs                 # rax = req, rdx = buf
    mov rbx, rax
    mov r15, rdx
    mov r13d, [rbx + REQ_OFF_CLIENT_FD]

.Lpp_loop:
    LOAD_ADDR rax, conn_len
    movzx r14d, word ptr [rax + r12*2] # buffered length
    cmp r14d, 4
    jb .Lpp_keep

    # Locate the end of the header block.
    lea rcx, [r15 + r14]               # end
    lea rdx, [rcx - 4]                 # last valid start of "\r\n\r\n"
    mov rsi, r15
.Lpp_scan:
    cmp rsi, rdx
    ja .Lpp_keep
    cmp dword ptr [rsi], 0x0a0d0a0d    # "\r\n\r\n"
    je .Lpp_parse
    inc rsi
    jmp .Lpp_scan

.Lpp_parse:
    mov rdi, rbx
    mov rsi, r15
    mov rdx, r14
    mov ecx, r13d
    call http_parse_request            # rax = flags
    mov rcx, REQ_F_ERR_MASK
    test rax, rcx
    jnz .Lpp_bad

    movzx edx, word ptr [rbx + REQ_OFF_BODY_OFF]
    mov ecx, [rbx + REQ_OFF_BODY_LEN]
    add rdx, rcx                       # bytes needed for this request
    test rdx, rdx
    jz .Lpp_bad
    cmp rdx, MAX_REQUEST_SIZE
    ja .Lpp_bad
    cmp r14d, edx
    jb .Lpp_keep                       # body not fully buffered yet
    mov [rsp], rdx                     # consumed count

    # Dispatch: user handler, else built-in static file server.
    mov rax, [rip + handler_fn]
    test rax, rax
    jz .Lpp_default
    mov rdi, rbx
    mov rsi, r15
    mov edx, r13d
    call rax
    mov rax, [rbx + REQ_OFF_FLAGS]
    test rax, REQ_F_CLOSE
    jnz .Lpp_close_after
    test rax, REQ_F_KEEPALIVE
    jz .Lpp_close_after
    jmp .Lpp_advance

.Lpp_default:
    mov rdi, r12
    mov rsi, rbx
    mov rdx, r15
    mov rcx, [rsp]
    call async_start_response
    mov eax, 2
    add rsp, 16
    jmp .Lpp_ret

.Lpp_advance:
    mov rdx, [rsp]                     # consumed
    mov r8, r14
    sub r8, rdx                        # leftover bytes
    lea rsi, [r15 + rdx]
    mov rdi, r15
    mov rcx, r8
    rep movsb                          # compact the next request to the front
    LOAD_ADDR rax, conn_len
    mov word ptr [rax + r12*2], r8w
    jmp .Lpp_loop

.Lpp_bad:
    # Malformed or oversized request: force the built-in 400 path and close.
    SET_REQ_FLAG REQ_F_ERR_BAD_URI, rbx
    mov rdi, rbx
    mov rsi, r15
    mov edx, r13d
    call serve_file_request
    jmp .Lpp_close_after

.Lpp_close_after:
    add rsp, 16
    mov rdi, r12
    call conn_close
    xor eax, eax
    jmp .Lpp_done

.Lpp_keep:
    mov eax, 1
    add rsp, 16
    jmp .Lpp_ret

.Lpp_done:
.Lpp_ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# conn_close(slot=rdi): close the client fd and release the slot.
# ------------------------------------------------------------------------------
conn_close:
    push rbx
    push r12

    mov r12, rdi
    mov rax, r12
    shl rax, 6
    LOAD_ADDR rbx, req_structs
    add rbx, rax
    LOAD_ADDR rax, slot_coalesce_cnt
    mov qword ptr [rax + r12*8], 0

    mov edi, [rbx + REQ_OFF_CLIENT_FD]
    test edi, edi
    jle .Lcc_release

    CLOSE rdi
    mov dword ptr [rbx + REQ_OFF_CLIENT_FD], -1

.Lcc_release:
    LOAD_ADDR rax, conn_len
    mov word ptr [rax + r12*2], 0
    mov rdi, r12
    call release_slot
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# close_idle_connections: retire keep-alive sockets that have no buffered bytes.
# Called when the ring's idle timer fires so idle connections cannot pin a
# worker's slots.
#
# A connection always has a RECV SQE in flight, and that in-flight request holds
# a kernel reference to the socket: close() alone would not send FIN while the
# recv is pending. shutdown(SHUT_RDWR) makes the pending recv complete with 0,
# and the recv completion path then performs the real close. No op is cancelled
# and no fd is yanked out from under the ring.
# ------------------------------------------------------------------------------
close_idle_connections:
    push rbx
    push r12
    push r13
    push r14
    push r15

    xor r14d, r14d
.Lci_loop:
    cmp r14d, MAX_CONN
    jae .Lci_done
    bt qword ptr [rip + active_mask], r14
    jnc .Lci_next
    LOAD_ADDR rax, slot_resp_flags
    test qword ptr [rax + r14*8], RESP_F_ACTIVE
    jnz .Lci_next
    LOAD_ADDR rax, conn_len
    cmp word ptr [rax + r14*2], 0
    jne .Lci_next

    mov rax, r14
    shl rax, 6
    LOAD_ADDR rbx, req_structs
    add rbx, rax
    mov edi, [rbx + REQ_OFF_CLIENT_FD]
    test edi, edi
    jle .Lci_next
    mov esi, SHUT_RDWR
    mov rax, SYS_SHUTDOWN
    syscall

.Lci_next:
    inc r14d
    jmp .Lci_loop

.Lci_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# serve_file_request(req=rdi, wire=rsi, fd=edx) -> eax (1 keep, 0 close)
# Built-in zero-copy static file server (used when no handler is registered).
# Preserves the callee-saved registers the event loop relies on.
# ------------------------------------------------------------------------------
serve_file_request:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi                        # r12 = req struct
    mov r13, rsi                        # r13 = wire buffer
    mov r14d, edx                       # r14d = client fd

    xor ebp, ebp                        # default: close after this response

    # Reject requests that tripped any security / protocol error flag
    mov rax, [r12 + REQ_OFF_FLAGS]
    mov rcx, REQ_F_ERR_MASK
    test rax, rcx
    jnz .Lsf_bad_request

    # HTTP/1.1 defaults to keep-alive unless "Connection: close" was seen.
    test rax, REQ_F_CLOSE
    jnz .Lsf_keep_decided
    test rax, REQ_F_KEEPALIVE
    jz .Lsf_keep_decided
    mov ebp, 1

.Lsf_keep_decided:
    movzx ebx, word ptr [r12 + REQ_OFF_URI_OFF]
    movzx r15d, word ptr [r12 + REQ_OFF_URI_LEN]

    # Point rdi at the URI and NUL-terminate it in place.
    # Absolute paths ("/etc/hostname") are served straight from the root.
    lea rdi, [r13 + rbx]
    mov byte ptr [rdi + r15], 0

    # open(rdi, O_RDONLY)
    xor esi, esi
    mov eax, 2
    syscall
    test eax, eax
    js .Lsf_not_found
    mov r12d, eax                       # r12d = file fd (req ptr no longer needed)

    # sys_fstat(fd, statbuf) to obtain exact byte size
    sub rsp, 144
    FSTAT r12d, rsp
    mov r15, [rsp + 48]                 # st_size is at offset 48
    add rsp, 144

    # Send headers with exact Content-Length, then stream the file
    HTTP_ALLOC
    HTTP_WRITE_STATUS_LINE 200, 11
    HTTP_WRITE_HEADER_KV "Server", "uhttp"
    test ebp, ebp
    jz .Lsf_hdr_close
    HTTP_WRITE_HEADER_KV "Connection", "keep-alive"
    jmp .Lsf_hdr_ct
.Lsf_hdr_close:
    HTTP_WRITE_HEADER_KV "Connection", "close"
.Lsf_hdr_ct:
    HTTP_WRITE_HEADER_KV "Content-Type", "text/plain"
    # NOTE: HTTP_SEND_FILE releases the HTTP_ALLOC scratchpad itself.
    HTTP_SEND_FILE r14, r12, r15

    CLOSE r12
    jmp .Lsf_return

.Lsf_not_found:
    HTTP_ALLOC
    HTTP_WRITE_STATUS_LINE 404, 11
    test ebp, ebp
    jz .Lsf_404_close
    HTTP_WRITE_HEADER_KV "Connection", "keep-alive"
    jmp .Lsf_404_body
.Lsf_404_close:
    HTTP_WRITE_HEADER_KV "Connection", "close"
.Lsf_404_body:
    HTTP_SEND_BODY r14, "404 Not Found\n"
    HTTP_DEALLOC
    jmp .Lsf_return

.Lsf_bad_request:
    xor ebp, ebp                        # malformed requests always close
    HTTP_ALLOC
    HTTP_WRITE_STATUS_LINE 400, 11
    HTTP_WRITE_HEADER_KV "Connection", "close"
    HTTP_SEND_BODY r14, "400 Bad Request\n"
    HTTP_DEALLOC

.Lsf_return:
    mov eax, ebp
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# ------------------------------------------------------------------------------
# itoa(u64 val)
# Writes ASCII representation of rsi directly into [rdi] and advances rdi.
# In:
#   rsi = unsigned 64-bit integer
#   rdi = write head pointer
# Out:
#   rdi = updated write head (pointing to next free byte)
# Clobbers: rax, rcx, rdx, r8
# ------------------------------------------------------------------------------
itoa:
    mov rax, rsi                        # Value to convert
    mov r8, rsp                         # Anchor stack pointer
    mov ecx, 10

.Lextract_loop:
    xor edx, edx
    div rcx                             # TODO: div too slow!
    add dl, '0'                         # Convert to ASCII
    dec rsp
    mov [rsp], dl                       # Push signle byte to stack
    test rax, rax
    jnz .Lextract_loop

.Lflush_loop:
    mov al, [rsp]
    mov [rdi], al                       # Read bytes in correct forward order
    inc rdi                             # Write to buffer
    inc rsp                             # Advance write head
    cmp rsp, r8
    jne .Lflush_loop

    ret

# ------------------------------------------------------------------------------
# http_send_response(fd, header_buf, header_len, body_buf, body_len)
# In:
#   rdi = client_fd
#   rsi = header buffer pointer
#   rdx = header length
#   rcx = body buffer pointer
#   r8  = body length
# Clobbers: rax, rcx, r11 (syscall)
# ------------------------------------------------------------------------------
http_send_response:
    sub rsp, 32                         # 32 bytes for struct iovec[2]

    # iov[0] = Header
    mov [rsp + 0], rsi
    mov [rsp + 8], rdx

    # iov[1] = Body
    mov [rsp + 16], rcx
    mov [rsp + 24], r8

    # sys_writev(fd, iov, 2)
    WRITEV rdi, rsp, 2

    add rsp, 32
    ret

# ------------------------------------------------------------------------------
# claim_slot -> rax (slot_id: 0..63, or -1 if full)
# Clobbers: rdx
# ------------------------------------------------------------------------------
claim_slot:
    mov rax, [rip + active_mask]
    not rax                             # Invert: 1s are now FREE slots
    test rax, rax
    jz .Lserver_busy                    # All 64 slots are occupied (HTTP 503)

    tzcnt rdx, rax                      # rdx = index of first available free bit (0..63)

    # Because uhttp runs multi-core and not multi-threaded,
    # we don't need any atomic operations!

    bts qword ptr [rip + active_mask], rdx   # Mark slot busy in the real mask

    mov rax, rdx                        # rax = claimed slot_id (0..63)
    ret

# ------------------------------------------------------------------------------
# release_slot(slot_id)
# In: rdi = slot_id (0..63)
# ------------------------------------------------------------------------------
release_slot:
    mov rax, [rip + active_mask]
    btr rax, rdi                                 # Reset bit to 0 (mark free)
    mov [rip + active_mask], rax
    ret

# ------------------------------------------------------------------------------
# get_slot_ptrs(slot_id) -> rax (req_struct*), rdx (wire_buf*)
# In:  rax = slot_id (0..63)
# Out: rax = pointer to http_request struct
#      rdx = pointer to 2 KB wire buffer
# Clobbers: rax, rdx
# ------------------------------------------------------------------------------
get_slot_ptrs:
    mov rdx, rax

    # 1. Struct pointer: base + (slot_id * 64)
    shl rax, 6
    lea r8, [rip + req_structs]
    add r8, rax

    # 2. Wire buffer pointer: base + (slot_id * 2048)
    shl rdx, 11
    lea r9, [rip + req_buffers]
    add r9, rdx

    mov rax, r8
    mov rdx, r9

    ret

.Lserver_busy:
    mov rax, -1
    ret

# ------------------------------------------------------------------------------
# http_parse_request(http_request *req, char *wire_buf, u64 len, int client_fd)
# Parses an in-memory request (used by the event loop after buffering).
# In:
#   rdi = pointer to 64-byte http_request struct target
#   rsi = wire buffer containing the request
#   rdx = number of valid bytes in the buffer
#   ecx = client socket file descriptor
# Out:
#   rax = 64-bit parsed flags mask
# Preserves: rbx, r12, r13, r14, r15
# ------------------------------------------------------------------------------
.global http_parse_request
http_parse_request:
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi                        # r12 = struct base pointer
    mov r13, rsi                        # r13 = wire buffer base pointer
    mov r15, rdx                        # r15 = valid bytes
    mov r14d, ecx                       # r14d = client_fd
    jmp .Lparse_body

# ------------------------------------------------------------------------------
# http_read_request(http_request *req, char *wire_buf, int client_fd)
# Blocking one-shot read + parse (kept for the socketpair-based test harness).
# In:
#   rdi = pointer to 64-byte http_request struct target
#   rsi = pointer to wire buffer receiving raw network data
#   edx = client socket file descriptor (client_fd)
# Out:
#   rax = 64-bit parsed flags mask (or -1 on disconnect / socket fault)
#   rdi = restored pointer to http_request struct base
# Preserves:
#   rbx, r12, r13, r14, r15
# ------------------------------------------------------------------------------
http_read_request:
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi                        # r12 = struct base pointer
    mov r13, rsi                        # r13 = wire buffer base pointer
    mov r14d, edx                       # r14d = client_fd

    # --------------------------------------------------------------------------
    # 1. Read wire data from client socket
    # --------------------------------------------------------------------------
    READ r14, r13, MAX_REQUEST_SIZE

    test rax, rax
    jle .Lread_error                    # <= 0: client disconnect or socket fault
    mov r15, rax                        # r15 = total bytes read

.Lparse_body:
    # --------------------------------------------------------------------------
    # 2. Fast Zero the 64-byte struct (1 cache line)
    # --------------------------------------------------------------------------
    xor eax, eax
    mov qword ptr [r12 + 0],  rax
    mov qword ptr [r12 + 8],  rax
    mov qword ptr [r12 + 16], rax
    mov qword ptr [r12 + 24], rax
    mov qword ptr [r12 + 32], rax
    mov qword ptr [r12 + 40], rax
    mov qword ptr [r12 + 48], rax
    mov qword ptr [r12 + 56], rax

    # Store client_fd directly into struct
    mov dword ptr [r12 + REQ_OFF_CLIENT_FD], r14d

    # Setup parser cursors
    mov rsi, r13                        # rsi = current scan cursor
    lea r14, [r13 + r15]                # r14 = buffer end boundary (r13 + bytes)

    # --------------------------------------------------------------------------
    # 3. Parse HTTP Method
    # --------------------------------------------------------------------------
    mov eax, [rsi]

.Lcheck_get:
    # "GET " (0x20544547)
    cmp eax, 0x20544547
    jne .Lcheck_post
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_GET
    add rsi, 4
    jmp .Lparse_uri

.Lcheck_post:
    # "POST" (0x54534f50) + ' '
    cmp eax, 0x54534f50
    jne .Lcheck_head
    cmp byte ptr [rsi + 4], ' '
    jne .Lcheck_head
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_POST
    add rsi, 5
    jmp .Lparse_uri

.Lcheck_head:
    # "HEAD" (0x44414548) + ' '
    cmp eax, 0x44414548
    jne .Lcheck_put
    cmp byte ptr [rsi + 4], ' '
    jne .Lcheck_put
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_HEAD
    add rsi, 5
    jmp .Lparse_uri

.Lcheck_put:
    # "PUT " (0x20545550)
    cmp eax, 0x20545550
    jne .Lcheck_delete
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_PUT
    add rsi, 4
    jmp .Lparse_uri

.Lcheck_delete:
    # "DELE" (0x454c4544) + "TE "
    cmp eax, 0x454c4544
    jne .Lcheck_options
    cmp word ptr [rsi + 4], 0x4554       # 'T', 'E'
    jne .Lcheck_options
    cmp byte ptr [rsi + 6], ' '
    jne .Lcheck_options
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_DELETE
    add rsi, 7
    jmp .Lparse_uri

.Lcheck_options:
    # "OPTI" (0x4954504f) + "ONS "
    cmp eax, 0x4954504f
    jne .Lcheck_patch
    cmp dword ptr [rsi + 4], 0x20534e4f  # 'O', 'N', 'S', ' '
    jne .Lcheck_patch
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_OPTIONS
    add rsi, 8
    jmp .Lparse_uri

.Lcheck_patch:
    # "PATC" (0x43544150) + "H "
    cmp eax, 0x43544150
    jne .Lunknown_method
    cmp word ptr [rsi + 4], 0x2048       # 'H', ' '
    jne .Lunknown_method
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_PATCH
    add rsi, 6
    jmp .Lparse_uri

.Lunknown_method:
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_METHOD_UNKNOWN
.Lskip_unknown_method:
    cmp rsi, r14
    jae .Lparse_abort
    lodsb                               # TODO: mov al, [rsi]; inc rsi might be faster
    cmp al, ' '
    jne .Lskip_unknown_method

    # --------------------------------------------------------------------------
    # 4. Parse URI & Query Strings
    # --------------------------------------------------------------------------
.Lparse_uri:
    # rsi points to start of URI
    mov rax, rsi
    sub rax, r13                        # rax = 16-bit uri_off
    mov [r12 + REQ_OFF_URI_OFF], ax

    mov rbx, rsi                        # rbx = anchor for URI start
    xor edx, edx                        # edx tracks query start (0 if none)

.Lscan_uri_loop:
    cmp rsi, r14
    jae .Lparse_abort
    mov al, [rsi]

    cmp al, ' '
    je .Luri_end
    cmp al, '?'
    jne .Lcheck_dot_traversal

    # Hit '?' query delimiter
    # TODO: probably even store as error instead of ignoring duplicate '?'
    test edx, edx
    jnz .Lskip_char                     # Ignore duplicate '?'

    # Calculate and store path length (stops right before '?')
    mov rcx, rsi
    sub rcx, rbx
    mov [r12 + REQ_OFF_URI_LEN], cx

    lea rdx, [rsi + 1]                  # rdx = query start address
    sub rdx, r13                        # 16-bit offset from buffer start
    mov [r12 + REQ_OFF_QUERY_OFF], dx
    SET_REQ_FLAG REQ_F_HAS_QUERY
    jmp .Lskip_char

.Lcheck_dot_traversal:
    # Path traversal check: check for "../"
    cmp al, '.'
    jne .Lskip_char
    cmp byte ptr [rsi + 1], '.'
    jne .Lskip_char
    cmp byte ptr [rsi + 2], '/'
    jne .Lskip_char
    SET_REQ_FLAG REQ_F_ERR_BAD_URI

.Lskip_char:
    inc rsi
    jmp .Lscan_uri_loop

.Luri_end:
    # If no '?' was found, calculate uri_len up to the space
    test edx, edx
    jnz .Lrecord_query_len
    mov rcx, rsi
    sub rcx, rbx
    mov [r12 + REQ_OFF_URI_LEN], cx
    jmp .Lfast_path_routes

.Lrecord_query_len:
    # Calculate query length: cursor - (r13 + query_off)
    mov rcx, rsi
    sub rcx, r13
    sub cx, [r12 + REQ_OFF_QUERY_OFF]
    mov [r12 + REQ_OFF_QUERY_LEN], cx

.Lfast_path_routes:
    # Fast path: check if path is root "/"
    movzx ecx, word ptr [r12 + REQ_OFF_URI_LEN]
    cmp ecx, 1
    jne .Lcheck_api_prefix
    cmp byte ptr [rbx], '/'
    jne .Lcheck_version
    SET_REQ_FLAG REQ_F_PATH_IS_ROOT
    jmp .Lcheck_version

.Lcheck_api_prefix:
    cmp ecx, 5
    jl .Lcheck_static_prefix
    cmp dword ptr [rbx], 0x6970612f     # "/api"
    jne .Lcheck_static_prefix
    cmp byte ptr [rbx + 4], '/'
    jne .Lcheck_static_prefix
    SET_REQ_FLAG REQ_F_PATH_IS_API

.Lcheck_static_prefix:
    cmp ecx, 8
    jl .Lcheck_version
    # Check for "/static/"
    mov rax, 0x2f6369746174732f
    cmp [rbx], rax
    jne .Lcheck_version
    SET_REQ_FLAG REQ_F_PATH_IS_STATIC

    # --------------------------------------------------------------------------
    # 5. Parse HTTP Protocol Version
    # --------------------------------------------------------------------------
.Lcheck_version:
    inc rsi                             # Skip space
    cmp rsi, r14
    jae .Lparse_abort

    mov rax, [rsi]
    # "HTTP/1.1" (0x312e312f50545448)
    mov rbx, 0x312e312f50545448
    cmp rax, rbx
    jne .Lcheck_http_10
    SET_REQ_FLAG (REQ_VER_11 | REQ_F_KEEPALIVE)
    add rsi, 8
    jmp .Lfind_first_crlf

.Lcheck_http_10:
    # "HTTP/1.0" (0x302e312f50545448)
    mov rbx, 0x302e312f50545448
    cmp rax, rbx
    jne .Lcheck_http_20
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_VER_10
    add rsi, 8
    jmp .Lfind_first_crlf

.Lcheck_http_20:
    # Must be a known major version with a '.' digit: "HTTP/2.x" or "HTTP/3.x".
    # Anything else (e.g. "HTTP/9.9") is rejected rather than silently treated
    # as HTTP/2.
    cmp dword ptr [rsi], 0x50545448     # "HTTP"
    jne .Lbad_version
    mov al, byte ptr [rsi + 5]          # major version digit
    cmp al, '2'
    je .Lhttp2_major
    cmp al, '3'
    je .Lhttp3_major
    jmp .Lbad_version

.Lhttp2_major:
    cmp byte ptr [rsi + 6], '.'
    jne .Lbad_version
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_VER_20
    add rsi, 8
    jmp .Lfind_first_crlf

.Lhttp3_major:
    cmp byte ptr [rsi + 6], '.'
    jne .Lbad_version
    or qword ptr [r12 + REQ_OFF_FLAGS], REQ_VER_30
    add rsi, 8
    jmp .Lfind_first_crlf

.Lbad_version:
    SET_REQ_FLAG REQ_F_ERR_BAD_VERSION

.Lfind_first_crlf:
    cmp rsi, r14
    jae .Lparse_abort
    cmp word ptr [rsi], 0x0a0d          # Find \r\n
    je .Lfirst_line_done
    inc rsi
    jmp .Lfind_first_crlf

.Lfirst_line_done:
    add rsi, 2                          # Skip \r\n

    # --------------------------------------------------------------------------
    # 6. Parse Header Lines Loop
    # --------------------------------------------------------------------------
.Lheader_loop:
    cmp rsi, r14
    jae .Lheaders_finished

    # Check for empty line (\r\n) indicating end of headers
    cmp word ptr [rsi], 0x0a0d
    je .Lheaders_finished

    # Read first 4 bytes for magic matching
    mov eax, [rsi]

    # --- Match "Host:" / "host:" ---
    cmp eax, 0x74736f48                 # "Host"
    je .Lmatch_host
    cmp eax, 0x74736f68                 # "host"
    je .Lmatch_host

    # --- Match "Conn" (Connection) ---
    cmp eax, 0x6e6e6f43                 # "Conn"
    je .Lmatch_connection
    cmp eax, 0x6e6e6f63                 # "conn"
    je .Lmatch_connection

    # --- Match "Cont" (Content-Length / Content-Type) ---
    cmp eax, 0x746e6f43                 # "Cont"
    je .Lmatch_content
    cmp eax, 0x746e6f63                 # "cont"
    je .Lmatch_content

    # --- Match "User" (User-Agent) ---
    cmp eax, 0x72657355                 # "User"
    je .Lmatch_ua
    cmp eax, 0x72657375                 # "user"
    je .Lmatch_ua

    # --- Match "Cook" (Cookie) ---
    cmp eax, 0x6b6f6f43                 # "Cook"
    je .Lmatch_cookie
    cmp eax, 0x6b6f6f63                 # "cook"
    je .Lmatch_cookie

    # --- Match "Auth" (Authorization) ---
    cmp eax, 0x68747541                 # "Auth"
    je .Lmatch_auth
    cmp eax, 0x68747561                 # "auth"
    je .Lmatch_auth

    # --- Match "Refe" (Referer) ---
    cmp eax, 0x65666552                 # "Refe"
    je .Lmatch_referer
    cmp eax, 0x65666572                 # "refe"
    je .Lmatch_referer

    # --- Match "Acce" (Accept / Accept-Encoding) ---
    cmp eax, 0x65636341                 # "Acce"
    je .Lmatch_accept
    cmp eax, 0x65636361                 # "acce"
    je .Lmatch_accept

    # --- Match "Tran" (Transfer-Encoding) ---
    cmp eax, 0x6e617254                 # "Tran"
    je .Lmatch_transfer_encoding

    # --- Fallback: Unknown Header ---
    jmp .Lhandle_other_header

# ------------------------------------------------------------------------------
# Header Extractors
# ------------------------------------------------------------------------------
.Lmatch_host:
    cmp byte ptr [rsi + 4], ':'
    jne .Lhandle_other_header
    TEST_REQ_FLAG REQ_F_HAS_HOST
    jnz .Lerr_multi_host
    SET_REQ_FLAG REQ_F_HAS_HOST
    add rsi, 5
    call .Lextract_val
    mov [r12 + REQ_OFF_HOST_OFF], ax
    mov [r12 + REQ_OFF_HOST_LEN], dx
    jmp .Lheader_loop

.Lerr_multi_host:
    SET_REQ_FLAG REQ_F_ERR_MULTI_HOST
    jmp .Lskip_to_crlf

.Lmatch_connection:
    # Skip past "Connection:"
    add rsi, 11
    call .Lextract_val
    # Inspect first 4 bytes of value
    mov eax, [r13 + rax]
    cmp eax, 0x736f6c63                 # "clos" (close)
    jne .Lcheck_keep
    SET_REQ_FLAG REQ_F_CLOSE
    CLEAR_REQ_FLAG REQ_F_KEEPALIVE
    jmp .Lheader_loop

.Lcheck_keep:
    cmp eax, 0x7065656b                 # "keep" (keep-alive, explicit)
    jne .Lcheck_upgrade
    SET_REQ_FLAG REQ_F_KEEPALIVE
    CLEAR_REQ_FLAG REQ_F_CLOSE
    jmp .Lheader_loop

.Lcheck_upgrade:
    cmp eax, 0x72677055                 # "Upgr" (Upgrade)
    jne .Lheader_loop
    SET_REQ_FLAG REQ_F_UPGRADE
    jmp .Lheader_loop

.Lmatch_content:
    # Differentiate Content-Length vs Content-Type
    # "ent-Length:" = 11 bytes past "Cont"
    cmp dword ptr [rsi + 4], 0x2d746e65 # "ent-"
    jne .Lhandle_other_header

    cmp dword ptr [rsi + 8], 0x676e654c # "Leng"
    je .Lis_content_length
    cmp dword ptr [rsi + 8], 0x65707954 # "Type"
    je .Lis_content_type
    jmp .Lhandle_other_header

.Lis_content_length:
    add rsi, 15                         # Skip "Content-Length:"
    call .Lextract_val
    # Parse decimal ASCII string at [r13 + rax] into integer
    lea rbx, [r13 + rax]
    movzx ecx, dx
    call .Lparse_int
    mov [r12 + REQ_OFF_BODY_LEN], eax
    SET_REQ_FLAG REQ_F_HAS_BODY

    cmp eax, MAX_BODY_SIZE
    jbe .Lheader_loop
    SET_REQ_FLAG REQ_F_ERR_BODY_LARGE
    jmp .Lheader_loop

.Lis_content_type:
    add rsi, 13                         # Skip "Content-Type:"
    call .Lextract_val
    mov [r12 + REQ_OFF_CT_OFF], ax
    mov [r12 + REQ_OFF_CT_LEN], dx
    SET_REQ_FLAG REQ_F_HAS_CT

    lea rbx, [r13 + rax]
    mov eax, [rbx]
    cmp eax, 0x6c707061                 # "appl"
    je .Lct_application
    cmp eax, 0x74786574                 # "text"
    je .Lct_text
    cmp eax, 0x746c756d                 # "mult"
    je .Lct_multipart
    jmp .Lheader_loop

.Lct_application:
    movzx eax, byte ptr [rbx + 12]      # char after "application/"
    cmp eax, 'j'
    je .Lct_json
    cmp eax, 'x'
    je .Lct_urlencoded
    cmp eax, 'o'
    je .Lct_octet
    jmp .Lheader_loop

.Lct_json:
    SET_REQ_FLAG REQ_F_CT_JSON
    jmp .Lheader_loop
.Lct_urlencoded:
    SET_REQ_FLAG REQ_F_CT_URLENCODED
    jmp .Lheader_loop
.Lct_octet:
    SET_REQ_FLAG REQ_F_CT_OCTET
    jmp .Lheader_loop
.Lct_text:
    SET_REQ_FLAG REQ_F_CT_TEXT
    jmp .Lheader_loop
.Lct_multipart:
    SET_REQ_FLAG REQ_F_CT_MULTIPART
    jmp .Lheader_loop

.Lmatch_ua:
    add rsi, 11                         # Skip "User-Agent:"
    call .Lextract_val
    mov [r12 + REQ_OFF_UA_OFF], ax
    mov [r12 + REQ_OFF_UA_LEN], dx
    SET_REQ_FLAG REQ_F_HAS_UA
    jmp .Lheader_loop

.Lmatch_cookie:
    add rsi, 7                          # Skip "Cookie:"
    call .Lextract_val
    mov [r12 + REQ_OFF_COOKIE_OFF], ax
    mov [r12 + REQ_OFF_COOKIE_LEN], dx
    SET_REQ_FLAG REQ_F_HAS_COOKIE
    jmp .Lheader_loop

.Lmatch_auth:
    add rsi, 14                         # Skip "Authorization:"
    call .Lextract_val
    mov [r12 + REQ_OFF_AUTH_OFF], ax
    mov [r12 + REQ_OFF_AUTH_LEN], dx
    SET_REQ_FLAG REQ_F_HAS_AUTH
    jmp .Lheader_loop

.Lmatch_referer:
    add rsi, 8                          # Skip "Referer:"
    call .Lextract_val
    mov [r12 + REQ_OFF_REF_OFF], ax
    mov [r12 + REQ_OFF_REF_LEN], dx
    SET_REQ_FLAG REQ_F_HAS_REFERER
    jmp .Lheader_loop

.Lmatch_accept:
    # Distinguish "Accept:" from "Accept-Encoding:"
    cmp byte ptr [rsi + 6], ':'
    je .Laccept_plain
    cmp byte ptr [rsi + 6], '-'
    jne .Lhandle_other_header
    mov al, byte ptr [rsi + 7]          # must be 'E'/'e' ("Encoding"), else other
    or al, 0x20
    cmp al, 'e'
    jne .Lhandle_other_header
    jmp .Laccept_encoding

.Laccept_plain:
    add rsi, 7                          # Skip "Accept:"
    call .Lextract_val
    SET_REQ_FLAG REQ_F_HAS_ACCEPT
    lea rbx, [r13 + rax]

    # application/json -> Accept: JSON
    cmp dword ptr [rbx], 0x6c707061     # "appl"
    jne .Laccept_check_html
    cmp byte ptr [rbx + 12], 'j'
    jne .Lheader_loop
    SET_REQ_FLAG REQ_F_ACCEPT_JSON
    jmp .Lheader_loop

.Laccept_check_html:
    cmp dword ptr [rbx], 0x74786574     # "text"
    jne .Lheader_loop
    cmp dword ptr [rbx + 5], 0x6c6d7468 # "html"
    jne .Lheader_loop
    SET_REQ_FLAG REQ_F_ACCEPT_HTML
    jmp .Lheader_loop

.Laccept_encoding:
    add rsi, 16                         # Skip "Accept-Encoding:"
    call .Lextract_val
    lea rbx, [r13 + rax]
    movzx ecx, dx                       # ecx = value length
    xor edx, edx                        # edx = scan index

.Lae_loop:
    cmp edx, ecx
    jae .Lheader_loop
    mov al, byte ptr [rbx + rdx]

    cmp al, 'g'
    je .Lae_try_gzip
    cmp al, 'b'
    je .Lae_try_br
    cmp al, 'z'
    je .Lae_try_zstd

.Lae_next:
    inc edx
    jmp .Lae_loop

.Lae_try_gzip:
    lea rsi, [rbx + rdx]
    cmp dword ptr [rsi], 0x70697a67     # "gzip"
    jne .Lae_next
    SET_REQ_FLAG REQ_F_GZIP_ACCEPTED
    jmp .Lae_next

.Lae_try_br:
    lea rsi, [rbx + rdx]
    cmp word ptr [rsi], 0x7262          # "br"
    jne .Lae_next
    SET_REQ_FLAG REQ_F_BR_ACCEPTED
    jmp .Lae_next

.Lae_try_zstd:
    lea rsi, [rbx + rdx]
    cmp dword ptr [rsi], 0x6474737a     # "zstd"
    jne .Lae_next
    SET_REQ_FLAG REQ_F_ZSTD_ACCEPTED
    jmp .Lae_next

.Lmatch_transfer_encoding:
    add rsi, 18                         # Skip "Transfer-Encoding:"
    call .Lextract_val
    mov eax, [r13 + rax]
    cmp eax, 0x6e756863                 # "chun" (chunked)
    jne .Lheader_loop
    SET_REQ_FLAG REQ_F_CHUNKED
    jmp .Lheader_loop

.Lhandle_other_header:
    # Bounds check against compile-time cap
    movzx eax, word ptr [r12 + REQ_OFF_OTHER_CNT]
    cmp eax, MAX_OTHER_HDRS
    jae .Lhdr_limit_exceeded

    # Check if other_hdrs_ptr was configured
    mov rdi, [r12 + REQ_OFF_OTHER_PTR]
    test rdi, rdi
    jz .Lskip_to_crlf

    # Record 4-byte slice: [offset: 16-bit, len: 16-bit]
    mov rbx, rsi
    sub rbx, r13                        # 16-bit line offset
    call .Lskip_to_crlf_len             # Returns line len in ecx

    shl ecx, 16
    or ecx, ebx                         # Pack: (len << 16) | offset
    mov [rdi + rax * 4], ecx
    inc word ptr [r12 + REQ_OFF_OTHER_CNT]
    jmp .Lheader_loop

.Lhdr_limit_exceeded:
    SET_REQ_FLAG REQ_F_ERR_HDR_LIMIT

.Lskip_to_crlf:
    cmp rsi, r14
    jae .Lheaders_finished
    cmp word ptr [rsi], 0x0a0d
    je .Ladvance_crlf
    inc rsi
    jmp .Lskip_to_crlf
.Ladvance_crlf:
    add rsi, 2
    jmp .Lheader_loop

# ------------------------------------------------------------------------------
# 7. Finalize & RFC 9112 Validation
# ------------------------------------------------------------------------------
.Lheaders_finished:
    add rsi, 2                          # Skip final \r\n

    # Record body offset
    mov rax, rsi
    sub rax, r13
    mov [r12 + REQ_OFF_BODY_OFF], eax

    # RFC 9112 Section 6.1: Reject request smuggling
    # If BOTH Chunked and Content-Length exist, trip error flag
    TEST_REQ_FLAG REQ_F_CHUNKED
    jz .Lfinalize_return
    TEST_REQ_FLAG REQ_F_HAS_BODY
    jz .Lfinalize_return
    SET_REQ_FLAG REQ_F_ERR_SMUGGLING

.Lfinalize_return:
    mov rax, [r12 + REQ_OFF_FLAGS]      # Return flags in rax

.Lparse_abort:
    mov rax, [r12 + REQ_OFF_FLAGS]      # Truncated parse: return flags seen so far
    mov rdi, r12                        # Restore pointer to struct base
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

.Lread_error:
    mov rdi, r12                        # Restore pointer to struct base
    mov rax, -1
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# ------------------------------------------------------------------------------
# Helper: .Lextract_val
# Skips leading spaces, finds \r\n, returns:
#   rax = 16-bit value offset
#   rdx = 16-bit value length
# Advances rsi past \r\n
# ------------------------------------------------------------------------------
.Lextract_val:
    # Skip spaces
.Lskip_sp:
    cmp byte ptr [rsi], ' '
    jne .Lstart_val
    inc rsi
    jmp .Lskip_sp

.Lstart_val:
    mov rax, rsi
    sub rax, r13                        # rax = offset

    mov rbx, rsi
.Lfind_end:
    cmp rsi, r14
    jae .Lval_at_end
    cmp word ptr [rsi], 0x0a0d
    je .Lfound_end
    inc rsi
    jmp .Lfind_end

.Lfound_end:
    mov rdx, rsi
    sub rdx, rbx                        # rdx = length
    add rsi, 2                          # Advance past \r\n
    ret

.Lval_at_end:
    mov rdx, rsi
    sub rdx, rbx
    ret

# ------------------------------------------------------------------------------
# Helper: .Lskip_to_crlf_len
# Advances rsi to next \r\n, returns line length in ecx
# ------------------------------------------------------------------------------
.Lskip_to_crlf_len:
    mov rbx, rsi
.Llen_loop:
    cmp rsi, r14
    jae .Llen_done
    cmp word ptr [rsi], 0x0a0d
    je .Llen_found
    inc rsi
    jmp .Llen_loop
.Llen_found:
    mov rcx, rsi
    sub rcx, rbx
    add rsi, 2
    ret
.Llen_done:
    mov rcx, rsi
    sub rcx, rbx
    ret

# ------------------------------------------------------------------------------
# Helper: .Lparse_int (Fast Base-10 ATOI)
# In:  rbx = pointer to ASCII string, ecx = length
# Out: eax = unsigned integer value
# ------------------------------------------------------------------------------
.Lparse_int:
    xor eax, eax
.Latoi_loop:
    test ecx, ecx
    jz .Latoi_done
    movzx edx, byte ptr [rbx]
    sub edx, '0'
    cmp edx, 9
    ja .Latoi_done
    imul eax, eax, 10
    add eax, edx
    inc rbx
    dec ecx
    jmp .Latoi_loop
.Latoi_done:
    ret
