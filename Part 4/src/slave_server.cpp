#include <iostream>
#include <fstream>
#include <string>
#include <map>  
#include <cstring>
#include <sqlite3.h>
#include <net-snmp/net-snmp-config.h>
#include <net-snmp/net-snmp-includes.h>
#include <net-snmp/agent/net-snmp-agent-includes.h>
#include <csignal>
#include "mongoose.h"
#include <libmemcached/memcached.hpp>
#include <algorithm>

static oid sensor_base_oid[] = {1, 3, 6, 1, 4, 1, 99999};
static bool keep_running = true;
static std::string g_db_path;
  
struct Context {
    sqlite3* db;
    memcached_st* memc;
};

void stop_agent(int sig) {
    keep_running = false;
}

bool get_latest_sensor_reading(const std::string& sensor_id, int field_type, std::string& result) {
    sqlite3* db;

    // Guaranteed absolute path check
    std::string db_file = g_db_path.empty() ? "/slave1.db" : g_db_path;

    if (sqlite3_open(db_file.c_str(), &db) != SQLITE_OK) {
        std::cerr << "[DB ERROR] Failed to open SQLite DB at: " << db_file << std::endl;
        return false;
    }

    std::cout << db_file << std::endl;

    std::string sql;
    if (field_type == 0){
        sql = "SELECT "
        "s.sensor_name "
        "FROM sensors s "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "LIMIT 1;";
        std::cout << sql << std::endl;
    }else if (field_type == 1){
        std::cout << "HIT3333" << std::endl;
        sql = "SELECT "
        "s.location "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    }else if (field_type == 2){
        std::cout << "HIT4444" << std::endl;
        sql =
        "SELECT "
        "r.value "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    }

    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {
        if (argc >= 1 && argv[0]) {
            std::string* value = static_cast<std::string*>(ptr);
            *value =
                "{"
                "\"data\":\"" + std::string(argv[0]) + "\""
                "}";
        }
        return 0;
    };

    char* err = nullptr;
    std::string json;
        
    sqlite3_exec(db, sql.c_str(), callback, &json, &err);
    sqlite3_close(db);

    if (err) {
        std::cerr << "[DB SQL ERROR]: " << err << std::endl;
        sqlite3_free(err);
        return false;
    }

    if (!json.empty()) {
        result = json;
        return true;
    }

    return false;
}


int handle_sensor_request(netsnmp_mib_handler *handler,
                         netsnmp_handler_registration *reginfo,
                         netsnmp_agent_request_info *reqinfo,
                         netsnmp_request_info *requests) {

    for (netsnmp_request_info *request = requests; request; request = request->next) {
        netsnmp_variable_list *var = request->requestvb;

        if (reqinfo->mode == MODE_GET) {
            // Check OID length: rootoid (.1.3.6.1.4.1.99999) + 2 extra sub-IDs (.type.sensor_id)
            if (var->name_length < reginfo->rootoid_len + 2) {
                std::cout << "[DEBUG] OID too short, length: " << var->name_length << std::endl;
                netsnmp_set_request_error(reqinfo, request, SNMP_NOSUCHINSTANCE);
                continue;
            }

            int field_type = static_cast<int>(var->name[reginfo->rootoid_len]);
            std::string sensor_id  = std::to_string(static_cast<int>(var->name[reginfo->rootoid_len + 1]));

            std::cout << "[DEBUG SNMP SLAVE] Parsed field_type: " << field_type 
                      << ", sensor_id: " << sensor_id << std::endl;

            std::string result;
            if (!get_latest_sensor_reading(sensor_id, field_type, result)) {
                    std::cout << "[DEBUG SNMP SLAVE] NOT FOUND in DB." << std::endl;
                    netsnmp_set_request_error(reqinfo, request, SNMP_NOSUCHINSTANCE);
                    continue;
            }

            // std::string response_str;
            // switch (field_type) {
            //     case 1: response_str = data.name; break;
            //     case 2: response_str = data.value; break;
            //     case 3: response_str = data.timestamp; break;
            //     default:
            //         netsnmp_set_request_error(reqinfo, request, SNMP_NOSUCHINSTANCE);
            //         continue;
            // }

            snmp_set_var_typed_value(var, ASN_OCTET_STR,
                                     reinterpret_cast<const u_char*>(result.c_str()),
                                     result.length());
        }
    }

    return SNMP_ERR_NOERROR;
}

int main(int argc, char* argv[]) {
    if (argc > 1) {
        g_db_path = argv[1];
    }

    std::cout << g_db_path << std::endl;

    signal(SIGINT, stop_agent);
    signal(SIGTERM, stop_agent);

    std::cout << "HIT3" << std::endl;

    // 1. Set agent role
    netsnmp_ds_set_boolean(NETSNMP_DS_APPLICATION_ID, NETSNMP_DS_AGENT_ROLE, 1);

    // 2. Connect via local TCP socket instead of a file socket
    netsnmp_ds_set_string(NETSNMP_DS_APPLICATION_ID, NETSNMP_DS_AGENT_X_SOCKET, "tcp:127.0.0.1:705");

    netsnmp_ds_set_boolean(NETSNMP_DS_APPLICATION_ID, NETSNMP_DS_AGENT_ROLE, 1);
    init_agent("sensor_snmp_subagent");
    init_snmp("sensor_snmp_subagent");

    std::cout << "HIT4" << std::endl;

    netsnmp_register_handler(
        netsnmp_create_handler_registration(
            "sensor_handler",
            handle_sensor_request,
            sensor_base_oid,
            OID_LENGTH(sensor_base_oid),
            HANDLER_CAN_RONLY
        )
    );

    while (keep_running) {
        std::cout << "HIT5" << std::endl;
        agent_check_and_process(1);
    }

    snmp_shutdown("sensor_snmp_subagent");
    return 0;
}
