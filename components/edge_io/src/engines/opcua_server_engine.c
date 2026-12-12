/**
 * @file opcua_server_engine.c
 * @brief 最小 OPC UA 服务端：open62541 UA_Server + ns=2 点位变量
 *
 * 见 opcua_server_engine.h 的边界说明。这里只做 G3 能自证的一半：
 * 真 open62541 服务端、内核分配端口、节点树可被 UA_Client 读写。
 */

#include "opcua_server_engine.h"

#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <open62541/server.h>
#include <open62541/server_config_default.h>
#ifdef UA_ENABLE_HISTORIZING
#include <open62541/plugin/historydata/history_data_backend_memory.h>
#include <open62541/plugin/historydata/history_data_gathering_default.h>
#include <open62541/plugin/historydata/history_database_default.h>
#endif

#include "edge_log.h"

typedef struct {
    opcua_server_t *owner;
    uint32_t point_id;
    double value;
    bool used;
    char name[OPCUA_SERVER_NAME_MAX];
} opcua_point_t;

#define OPCUA_SERVER_MAX_METHODS 4
typedef struct {
    char name[OPCUA_SERVER_NAME_MAX];
    size_t input_count;
    opcua_server_method_fn fn;
    void *ctx;
    bool used;
} opcua_method_t;

struct opcua_server_s {
    UA_Server *server;
    UA_UInt16 ns; /* 注册得到的 ns=2 命名空间下标，不假设固定值 */
    int port;
    bool started;
    bool startup_done; /* UA_Server_run_startup 与 iterate 必须在同一线程 */
    opcua_server_io_port_t io;
    pthread_mutex_t lock; /* 保护 points[]：read/write 回调与 update_point 并发 */
    opcua_point_t points[OPCUA_SERVER_MAX_POINTS];
    UA_NodeId method_parent;
    bool method_parent_used;
    opcua_method_t methods[OPCUA_SERVER_MAX_METHODS];
#ifdef UA_ENABLE_HISTORIZING
    bool history; /* 历史后端已启用；点位加入时注册 */
    bool history_external; /* 后端由调用方提供（持久化），引擎不释放 */
    UA_HistoryDataBackend history_shared;
    UA_HistoryDataGathering gathering;
    /* 每个点位的后端副本：gathering 的 deleteMembers 不释放它们，stop 自己收。 */
    UA_HistoryDataBackend backends[OPCUA_SERVER_MAX_POINTS];
    bool backend_used[OPCUA_SERVER_MAX_POINTS];
#endif
};

size_t opcua_server_storage_size(void) {
    return sizeof(opcua_server_t);
}

#ifdef UA_ENABLE_HISTORIZING
/* 失败路径：config 清理已释放 gathering，副本指针必须清零。 */
static void _history_reset(opcua_server_t *s) {
    memset(&s->gathering, 0, sizeof(s->gathering));
    memset(&s->history_shared, 0, sizeof(s->history_shared));
    memset(s->backends, 0, sizeof(s->backends));
    memset(s->backend_used, 0, sizeof(s->backend_used));
    s->history = false;
    s->history_external = false;
}
#endif

static opcua_point_t *_find_point(opcua_server_t *s, uint32_t point_id) {
    for (size_t i = 0; i < OPCUA_SERVER_MAX_POINTS; i++) {
        if (s->points[i].used && s->points[i].point_id == point_id) return &s->points[i];
    }
    return NULL;
}

static UA_StatusCode _socket_read(UA_Server *server, const UA_NodeId *session_id,
                                  void *session_context, const UA_NodeId *node_id,
                                  void *node_context, UA_Boolean include_source_ts,
                                  const UA_NumericRange *range, UA_DataValue *value);
static UA_StatusCode _socket_write(UA_Server *server, const UA_NodeId *session_id,
                                   void *session_context, const UA_NodeId *node_id,
                                   void *node_context, const UA_NumericRange *range,
                                   const UA_DataValue *value);

static UA_StatusCode _socket_read(UA_Server *server, const UA_NodeId *session_id,
                                  void *session_context, const UA_NodeId *node_id,
                                  void *node_context, UA_Boolean include_source_ts,
                                  const UA_NumericRange *range, UA_DataValue *value) {
    (void)server;
    (void)session_id;
    (void)session_context;
    (void)node_id;
    (void)range;
    opcua_point_t *p = (opcua_point_t *)node_context;
    if (!p || !value) return UA_STATUSCODE_BADINTERNALERROR;

    pthread_mutex_lock(&p->owner->lock);
    double current = p->value;
    pthread_mutex_unlock(&p->owner->lock);
    UA_Variant_setScalarCopy(&value->value, &current, &UA_TYPES[UA_TYPES_DOUBLE]);
    value->hasValue = true;
    if (include_source_ts) {
        value->hasSourceTimestamp = true;
        value->sourceTimestamp = UA_DateTime_now();
    }
    return UA_STATUSCODE_GOOD;
}

static UA_StatusCode _socket_write(UA_Server *server, const UA_NodeId *session_id,
                                   void *session_context, const UA_NodeId *node_id,
                                   void *node_context, const UA_NumericRange *range,
                                   const UA_DataValue *value) {
    (void)server;
    (void)session_id;
    (void)session_context;
    (void)node_id;
    (void)range;
    opcua_point_t *p = (opcua_point_t *)node_context;
    if (!p || !value || !value->hasValue ||
        !UA_Variant_hasScalarType(&value->value, &UA_TYPES[UA_TYPES_DOUBLE])) {
        return UA_STATUSCODE_BADTYPEMISMATCH;
    }
    double v = *(UA_Double *)value->value.data;
    /* 写路径必须过消费者端口（组合根再走聚合根）；拒绝时节点值保持不变。
     * 端口在锁外调用，允许消费者回调里再碰本引擎而不自锁。 */
    int rc = p->owner->io.on_write ? p->owner->io.on_write(p->owner->io.ctx, p->point_id, v) : 0;
    if (rc == 0) {
        pthread_mutex_lock(&p->owner->lock);
        p->value = v;
        pthread_mutex_unlock(&p->owner->lock);
    }
    return rc == 0 ? UA_STATUSCODE_GOOD : UA_STATUSCODE_BADNOTWRITABLE;
}

/* open62541 支持 port 0，但不回读内核分配的端口。先在回环上探一个空闲端口；
 * shortcut: 探测与 bind 之间有极小的竞态窗口，端口冲突时 start 返回失败。 */
static int _pick_free_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    socklen_t len = sizeof(addr);
    if (rc == 0) rc = getsockname(fd, (struct sockaddr *)&addr, &len);
    close(fd);
    if (rc != 0) return -1;
    return ntohs(addr.sin_port);
}

opcua_server_t *opcua_server_init_in(void *storage, size_t storage_size,
                                     const opcua_server_io_port_t *port) {
    if (!storage || storage_size < sizeof(opcua_server_t)) return NULL;
    opcua_server_t *s = (opcua_server_t *)storage;
    memset(s, 0, sizeof(*s));
    if (port) s->io = *port;
    return s;
}

int opcua_server_start_ex(opcua_server_t *s, const opcua_server_options_t *opts) {
    if (!s || s->started || !opts) return -1;
    int port = opts->port;
    if (port == 0) port = _pick_free_port();
    if (port <= 0 || port > 65535) return -1;
    bool secure = opts->certificate && opts->certificate_size > 0 && opts->private_key &&
                  opts->private_key_size > 0;
    if ((opts->certificate || opts->private_key) && !secure) return -1;
    /* A backend without history=true is a caller error, never silently ignored. */
    if (!opts->history && opts->history_backend) return -1;
#ifdef UA_ENABLE_HISTORIZING
    if (opts->history_backend) {
        const UA_HistoryDataBackend *hb = opts->history_backend;
        if (!hb->context || !hb->serverSetHistoryData || !hb->getDateTimeMatch ||
            !hb->getEnd || !hb->firstIndex || !hb->lastIndex || !hb->resultSize ||
            !hb->copyDataValues || !hb->getDataValue || !hb->boundSupported ||
            !hb->timestampsToReturnSupported)
            return -1;
    }
#endif

    UA_Server *server = UA_Server_new();
    if (!server) return -1;

    UA_ServerConfig *cfg = UA_Server_getConfig(server);
    UA_StatusCode st = UA_ServerConfig_setMinimal(cfg, (UA_UInt16)port, NULL);
    if (st == UA_STATUSCODE_GOOD && secure) {
#ifdef UA_ENABLE_ENCRYPTION
        UA_ByteString cert = {opts->certificate_size,
                              (UA_Byte *)(uintptr_t)opts->certificate};
        UA_ByteString key = {opts->private_key_size, (UA_Byte *)(uintptr_t)opts->private_key};
        st = UA_ServerConfig_addSecurityPolicyBasic256Sha256(cfg, &cert, &key);
        if (st == UA_STATUSCODE_GOOD) {
            st = UA_ServerConfig_addEndpoint(
                cfg, UA_STRING("http://opcfoundation.org/UA/SecurityPolicy#Basic256Sha256"),
                UA_MESSAGESECURITYMODE_SIGNANDENCRYPT);
        }
#else
        st = UA_STATUSCODE_BADNOTSUPPORTED; /* 请求了加密但库里没编 */
#endif
    }
    if (st == UA_STATUSCODE_GOOD && opts->history) {
#ifdef UA_ENABLE_HISTORIZING
        UA_HistoryDataGathering gathering =
            UA_HistoryDataGathering_Default(OPCUA_SERVER_MAX_POINTS);
        if (!gathering.context) {
            st = UA_STATUSCODE_BADOUTOFMEMORY;
        } else {
            UA_HistoryDatabase db = UA_HistoryDatabase_default(gathering);
            if (!db.context) {
                gathering.deleteMembers(&gathering);
                st = UA_STATUSCODE_BADOUTOFMEMORY;
            } else {
                cfg->historizingEnabled = true;
                cfg->historyDatabase = db;
                s->gathering = gathering;
                s->history = true;
                if (opts->history_backend) {
                    s->history_external = true;
                    s->history_shared = *opts->history_backend;
                }
            }
        }
#else
        st = UA_STATUSCODE_BADNOTSUPPORTED; /* 请求了历史但库里没编 */
#endif
    }
    if (st != UA_STATUSCODE_GOOD) {
        UA_Server_delete(server); /* config clear 释放已挂上的历史后端 */
#ifdef UA_ENABLE_HISTORIZING
        _history_reset(s);
#endif
        return -1;
    }

    /* setMinimal 的 URL 是 "opc.tcp://:<port>"，会绑主机名/IPv6 any，IPv4
     * 回环连不上。显式绑 0.0.0.0，IPv4 客户端可达。 */
    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://0.0.0.0:%d", port);
    if (cfg->serverUrlsSize == 0) {
        UA_Server_delete(server);
#ifdef UA_ENABLE_HISTORIZING
        _history_reset(s);
#endif
        return -1;
    }
    UA_String_clear(&cfg->serverUrls[0]);
    cfg->serverUrls[0] = UA_STRING_ALLOC(url);
    if (!cfg->serverUrls[0].data) {
        UA_Server_delete(server);
#ifdef UA_ENABLE_HISTORIZING
        _history_reset(s);
#endif
        return -1;
    }

    UA_ObjectAttributes folder_attr = UA_ObjectAttributes_default;
    folder_attr.displayName = UA_LOCALIZEDTEXT("en-US", "Points");
    UA_UInt16 ns = UA_Server_addNamespace(server, "urn:edgec:iems:northbound");
    if (ns == 0) {
        UA_Server_delete(server);
#ifdef UA_ENABLE_HISTORIZING
        _history_reset(s);
#endif
        return -1;
    }
    UA_NodeId folder_id = UA_NODEID_STRING(ns, "Points");
    st = UA_Server_addObjectNode(server, folder_id,
                                 UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER),
                                 UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                                 UA_QUALIFIEDNAME(ns, "Points"),
                                 UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), folder_attr, NULL,
                                 NULL);
    if (st != UA_STATUSCODE_GOOD) {
        UA_Server_delete(server);
#ifdef UA_ENABLE_HISTORIZING
        _history_reset(s);
#endif
        return -1;
    }

    /* UA_Server_run_startup 不开监听；真正的 bind/listen 在第一次 iterate 里。
     * open62541 的事件循环按线程使用，startup 必须和 iterate 同一个线程。 */
    s->server = server;
    s->ns = ns;
    s->port = port;
    s->started = true;
    s->startup_done = false;
    pthread_mutex_init(&s->lock, NULL);
    LOG_INFO(LOG_CAT_NB, "OPC UA server configured at opc.tcp://0.0.0.0:%d (ns=%u Points, "
                         "history=%d, secure=%d)",
             port, (unsigned)ns, opts->history ? 1 : 0, secure ? 1 : 0);
    return 0;
}

int opcua_server_start(opcua_server_t *s, int port) {
    opcua_server_options_t opts = {.port = port};
    return opcua_server_start_ex(s, &opts);
}

int opcua_server_port(const opcua_server_t *s) {
    return s ? s->port : -1;
}

int opcua_server_add_point(opcua_server_t *s, const char *name, uint32_t point_id) {
    if (!s || !s->started || !name || !name[0] || strlen(name) >= OPCUA_SERVER_NAME_MAX) {
        return -1;
    }
    pthread_mutex_lock(&s->lock);
    if (_find_point(s, point_id)) {
        pthread_mutex_unlock(&s->lock);
        return -1;
    }
    opcua_point_t *p = NULL;
    for (size_t i = 0; i < OPCUA_SERVER_MAX_POINTS; i++) {
        if (!s->points[i].used) {
            p = &s->points[i];
            break;
        }
    }
    if (!p) {
        pthread_mutex_unlock(&s->lock);
        return -1;
    }

    memset(p, 0, sizeof(*p));
    p->owner = s;
    p->point_id = point_id;
    snprintf(p->name, sizeof(p->name), "%s", name);
    /* 先发布槽位再调 open62541：节点构造会读数据源（回调会拿同一把锁），
     * 持锁调用会自锁。槽位在锁内可见，回调读到的就是这里填的值。 */
    p->used = true;
    pthread_mutex_unlock(&s->lock);

    UA_VariableAttributes attr = UA_VariableAttributes_default;
    attr.displayName = UA_LOCALIZEDTEXT("en-US", p->name);
    attr.dataType = UA_TYPES[UA_TYPES_DOUBLE].typeId;
    attr.valueRank = UA_VALUERANK_SCALAR;
    /* 默认属性只给 READ/STATUSWRITE/TIMESTAMPWRITE，客户端写会被服务端在
     * 进入数据源回调之前拒掉。 */
    attr.accessLevel = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
#ifdef UA_ENABLE_HISTORIZING
    if (s->history) attr.accessLevel |= UA_ACCESSLEVELMASK_HISTORYREAD;
#endif
    UA_Double zero = 0.0;
    UA_Variant_setScalar(&attr.value, &zero, &UA_TYPES[UA_TYPES_DOUBLE]);

    UA_CallbackValueSource evs = {.read = _socket_read, .write = _socket_write};
    UA_NodeId out_id;
    UA_StatusCode st = UA_Server_addCallbackValueSourceVariableNode(
        s->server, UA_NODEID_STRING(s->ns, p->name), UA_NODEID_STRING(s->ns, "Points"),
        UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(s->ns, p->name),
        UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, evs, p, &out_id);
    if (st != UA_STATUSCODE_GOOD) {
        pthread_mutex_lock(&s->lock);
        memset(p, 0, sizeof(*p));
        pthread_mutex_unlock(&s->lock);
        return -1;
    }
#ifdef UA_ENABLE_HISTORIZING
    if (s->history) {
        UA_HistorizingNodeIdSettings hs;
        memset(&hs, 0, sizeof(hs));
        hs.historizingBackend = s->history_external
                                    ? s->history_shared
                                    : UA_HistoryDataBackend_Memory(8, 64);
        hs.maxHistoryDataResponseSize = 100;
        hs.historizingUpdateStrategy = UA_HISTORIZINGUPDATESTRATEGY_VALUESET;
        UA_StatusCode hst = UA_STATUSCODE_BADOUTOFMEMORY;
        if (hs.historizingBackend.context) {
            hst = s->gathering.registerNodeId(s->server, s->gathering.context, &out_id, hs);
        }
        if (hst != UA_STATUSCODE_GOOD) {
            if (hs.historizingBackend.context && !s->history_external) {
                hs.historizingBackend.deleteMembers(&hs.historizingBackend);
            }
            UA_Server_deleteNode(s->server, out_id, true);
            pthread_mutex_lock(&s->lock);
            memset(p, 0, sizeof(*p));
            pthread_mutex_unlock(&s->lock);
            UA_NodeId_clear(&out_id);
            return -1;
        }
        if (!s->history_external) {
            size_t slot = (size_t)(p - s->points);
            s->backends[slot] = hs.historizingBackend;
            s->backend_used[slot] = true;
        }
        /* 设置节点 Historizing 属性，服务端写路径才会送进历史后端。 */
        (void)UA_Server_writeHistorizing(s->server, out_id, true);
    }
#endif
    UA_NodeId_clear(&out_id);
    return 0;
}

#ifdef UA_ENABLE_METHODCALLS
static UA_StatusCode _method_trampoline(UA_Server *server, const UA_NodeId *session_id,
                                        void *session_context, const UA_NodeId *method_id,
                                        void *method_context, const UA_NodeId *object_id,
                                        void *object_context, size_t input_size,
                                        const UA_Variant *input, size_t output_size,
                                        UA_Variant *output) {
    (void)server;
    (void)session_id;
    (void)session_context;
    (void)method_id;
    (void)object_id;
    (void)object_context;
    opcua_method_t *m = (opcua_method_t *)method_context;
    if (!m || !m->used || !output || output_size < 1 || input_size != m->input_count) {
        return UA_STATUSCODE_BADINTERNALERROR;
    }
    if (input_size > 4) return UA_STATUSCODE_BADINTERNALERROR;
    char argbuf[4][96];
    const char *args[4] = {0};
    for (size_t i = 0; i < input_size; i++) {
        if (!input || !UA_Variant_hasScalarType(&input[i], &UA_TYPES[UA_TYPES_STRING])) {
            return UA_STATUSCODE_BADTYPEMISMATCH;
        }
        const UA_String *s = (const UA_String *)input[i].data;
        if (!s || s->length >= sizeof(argbuf[i])) return UA_STATUSCODE_BADINVALIDARGUMENT;
        memcpy(argbuf[i], s->data, s->length);
        argbuf[i][s->length] = '\0';
        args[i] = argbuf[i];
    }
    char outbuf[512];
    outbuf[0] = '\0';
    if (m->fn(m->ctx, args, input_size, outbuf, sizeof(outbuf)) != 0) {
        return UA_STATUSCODE_BADINTERNALERROR;
    }
    UA_String out = UA_STRING(outbuf);
    UA_Variant_setScalarCopy(&output[0], &out, &UA_TYPES[UA_TYPES_STRING]);
    return UA_STATUSCODE_GOOD;
}

static int _ensure_method_parent(opcua_server_t *s) {
    if (s->method_parent_used) return 0;
    UA_ObjectAttributes attr = UA_ObjectAttributes_default;
    attr.displayName = UA_LOCALIZEDTEXT("en-US", "Vendor");
    UA_StatusCode st = UA_Server_addObjectNode(
        s->server, UA_NODEID_STRING(s->ns, "Vendor"),
        UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER),
        UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES), UA_QUALIFIEDNAME(s->ns, "Vendor"),
        UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), attr, NULL, &s->method_parent);
    if (st != UA_STATUSCODE_GOOD) return -1;
    s->method_parent_used = true;
    return 0;
}
#endif

int opcua_server_add_method(opcua_server_t *s, const char *name, size_t input_count,
                            opcua_server_method_fn fn, void *ctx) {
    if (!s || !s->started || !name || !name[0] || strlen(name) >= OPCUA_SERVER_NAME_MAX ||
        !fn || input_count > 4) {
        return -1;
    }
#ifdef UA_ENABLE_METHODCALLS
    opcua_method_t *m = NULL;
    pthread_mutex_lock(&s->lock);
    for (size_t i = 0; i < OPCUA_SERVER_MAX_METHODS; i++) {
        if (s->methods[i].used && strcmp(s->methods[i].name, name) == 0) {
            pthread_mutex_unlock(&s->lock);
            return -1;
        }
    }
    for (size_t i = 0; i < OPCUA_SERVER_MAX_METHODS; i++) {
        if (!s->methods[i].used) {
            m = &s->methods[i];
            break;
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (!m || _ensure_method_parent(s) != 0) return -1;
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->input_count = input_count;
    m->fn = fn;
    m->ctx = ctx;

    static const char *const arg_names[] = {"device", "function", "value", "arg4"};
    UA_Argument in_args[4];
    for (size_t i = 0; i < input_count; i++) {
        UA_Argument_init(&in_args[i]);
        in_args[i].name = UA_STRING((char *)arg_names[i]);
        in_args[i].dataType = UA_TYPES[UA_TYPES_STRING].typeId;
        in_args[i].valueRank = UA_VALUERANK_SCALAR;
        in_args[i].description = UA_LOCALIZEDTEXT("en-US", (char *)arg_names[i]);
    }
    UA_Argument out_arg;
    UA_Argument_init(&out_arg);
    out_arg.name = UA_STRING("result");
    out_arg.dataType = UA_TYPES[UA_TYPES_STRING].typeId;
    out_arg.valueRank = UA_VALUERANK_SCALAR;
    out_arg.description = UA_LOCALIZEDTEXT("en-US", "result");

    UA_MethodAttributes attr = UA_MethodAttributes_default;
    attr.displayName = UA_LOCALIZEDTEXT("en-US", m->name);
    attr.executable = true;
    attr.userExecutable = true;
    UA_NodeId out_id;
    UA_StatusCode st = UA_Server_addMethodNode(
        s->server, UA_NODEID_STRING(s->ns, m->name), s->method_parent,
        UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(s->ns, m->name), attr,
        _method_trampoline, input_count, input_count ? in_args : NULL, 1, &out_arg, m, &out_id);
    if (st != UA_STATUSCODE_GOOD) {
        m->fn = NULL;
        m->ctx = NULL;
        return -1;
    }
    m->used = true;
    UA_NodeId_clear(&out_id);
    return 0;
#else
    (void)ctx;
    return -1;
#endif
}

int opcua_server_update_point(opcua_server_t *s, uint32_t point_id, double value) {    if (!s || !s->started) return -1;
    pthread_mutex_lock(&s->lock);
    opcua_point_t *p = _find_point(s, point_id);
    if (p) p->value = value;
    pthread_mutex_unlock(&s->lock);
    return p ? 0 : -1;
}

void opcua_server_iterate(opcua_server_t *s) {
    if (!s || !s->server) return;
    if (!s->startup_done) {
        UA_StatusCode st = UA_Server_run_startup(s->server);
        if (st != UA_STATUSCODE_GOOD) {
            LOG_ERROR(LOG_CAT_NB, "OPC UA server startup failed: 0x%08x", (unsigned)st);
            return;
        }
        s->startup_done = true;
        LOG_INFO(LOG_CAT_NB, "OPC UA server listening at opc.tcp://0.0.0.0:%d", s->port);
    }
    UA_Server_run_iterate(s->server, false);
}

void opcua_server_stop(opcua_server_t *s) {
    if (!s || !s->server) return;
    if (s->startup_done) UA_Server_run_shutdown(s->server);
    UA_Server_delete(s->server);
    if (s->method_parent_used) {
        UA_NodeId_clear(&s->method_parent);
        s->method_parent_used = false;
    }
    memset(s->methods, 0, sizeof(s->methods));
#ifdef UA_ENABLE_HISTORIZING
    /* gathering 的 deleteMembers 不释放每点位后端；副本由引擎自己收。
     * 调用方给的持久化后端不归引擎所有。 */
    for (size_t i = 0; i < OPCUA_SERVER_MAX_POINTS && !s->history_external; i++) {
        if (s->backend_used[i] && s->backends[i].deleteMembers) {
            s->backends[i].deleteMembers(&s->backends[i]);
        }
    }
    _history_reset(s);
#endif
    s->server = NULL;
    s->started = false;
    s->startup_done = false;
    s->port = 0;
    pthread_mutex_destroy(&s->lock);
}
