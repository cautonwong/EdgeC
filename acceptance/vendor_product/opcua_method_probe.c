/**
 * @file opcua_method_probe.c
 * @brief Minimal OPC UA client probe for the vendor expert methods.
 *
 * Usage: opcua_method_probe <port> <method> <arg> [<arg> ...]
 * Connects anonymously to opc.tcp://127.0.0.1:<port>, calls the method under
 * ns=2;s=Vendor with UA_String inputs, and prints:
 *   CALL <method> rc=0x<status> outputs=<n>
 *   OUT 0=<string>
 * Exit 0 only when the call succeeded and returned one string output.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/types.h>

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <port> <method> <arg> [<arg> ...]\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "bad port %s\n", argv[1]);
        return 2;
    }
    UA_Client *client = UA_Client_new();
    if (!client) return 2;
    UA_ClientConfig *cc = UA_Client_getConfig(client);
    if (UA_ClientConfig_setDefault(cc) != UA_STATUSCODE_GOOD) {
        UA_Client_delete(client);
        return 2;
    }
    cc->timeout = 3000;
    char url[64];
    snprintf(url, sizeof(url), "opc.tcp://127.0.0.1:%d", port);
    UA_StatusCode st = UA_Client_connect(client, url);
    if (st != UA_STATUSCODE_GOOD) {
        fprintf(stderr, "connect failed: 0x%08x\n", (unsigned)st);
        UA_Client_delete(client);
        return 2;
    }

    size_t arg_count = (size_t)(argc - 3);
    UA_Variant *inputs = UA_Array_new(arg_count, &UA_TYPES[UA_TYPES_VARIANT]);
    if (!inputs) {
        UA_Client_disconnect(client);
        UA_Client_delete(client);
        return 2;
    }
    for (size_t i = 0; i < arg_count; i++) {
        UA_String s = UA_STRING(argv[3 + i]);
        UA_Variant_setScalarCopy(&inputs[i], &s, &UA_TYPES[UA_TYPES_STRING]);
    }
    UA_Variant *outputs = NULL;
    size_t nout = 0;
    st = UA_Client_call(client, UA_NODEID_STRING(2, "Vendor"), UA_NODEID_STRING(2, argv[2]),
                        arg_count, inputs, &nout, &outputs);
    printf("CALL %s rc=0x%08x outputs=%zu\n", argv[2], (unsigned)st, nout);
    int rc = (st == UA_STATUSCODE_GOOD && nout >= 1) ? 0 : 1;
    if (nout >= 1 && outputs &&
        UA_Variant_hasScalarType(&outputs[0], &UA_TYPES[UA_TYPES_STRING])) {
        UA_String *s = (UA_String *)outputs[0].data;
        printf("OUT 0=%.*s\n", (int)s->length, (char *)s->data);
    } else {
        rc = 1;
    }
    UA_Array_delete(outputs, nout, &UA_TYPES[UA_TYPES_VARIANT]);
    UA_Array_delete(inputs, arg_count, &UA_TYPES[UA_TYPES_VARIANT]);
    UA_Client_disconnect(client);
    UA_Client_delete(client);
    return rc;
}
