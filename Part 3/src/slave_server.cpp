#include "mongoose.h"
#include <iostream>
#include <fstream>
#include <string>
#include <map>  
#include <cstring>
#include <sqlite3.h>
#include <libmemcached/memcached.hpp>
#include <algorithm>
  
struct Context {
    sqlite3* db;
    memcached_st* memc;
    struct mg_connection* mqtt_conn;
    bool pub_status = false;
};

struct CallbackContext{
    struct mg_connection* conn;
};
  
time_t expiration_seconds = 300;
size_t cache_values_length = 300;

// ----------------------
// Helper Functions
// ----------------------

std::string extract_value(const std::string& input, const std::string key) {
    size_t start = input.find(key);
    if (start == std::string::npos) return "";

    start += key.length();
    size_t end = input.find("\"", start);

    return input.substr(start, end - start);
}

// ----------------------
// Read & Write Memcache
// ----------------------

bool read_cache(memcached_st* memc, std::string key, size_t value_length, std::string& retrieved_value){
    uint32_t flags;
    memcached_return rc;
    char* rv = memcached_get(memc, key.c_str(), key.length(), &value_length, &flags, &rc);
    
    if (rv != nullptr)
        retrieved_value = std::string(rv);

    if (rc == MEMCACHED_SUCCESS) {
        std::cout << "[DEBUG] CACHE READ SUCCESSFUL: " << std::string(retrieved_value, value_length) << std::endl;
    } else {
        std::cerr << "[DEBUG] CACHE READ FAILED: " << memcached_strerror(memc, rc) << std::endl;
    }
    
    if (rv) free(rv);
    return !retrieved_value.empty();    
}

bool write_cache(memcached_st* memc, std::string key, std::string value){
    memcached_return rc = memcached_set(memc, key.c_str(), key.length(), value.c_str(), value.length(), expiration_seconds, 0);

    if (rc == MEMCACHED_SUCCESS) {
        std::cout << "[DEBUG] SUCCESSFULLY CACHED: " << key << std::endl;
        return 1;
    } else {
        std::cerr << "[DEBUG] CACHING FAILED: " << memcached_strerror(memc, rc) << std::endl;
        return 0;
    }
}

// ----------------------
// Query Local Database
// ----------------------

bool query_local(sqlite3* db, const std::string& sensor_id, const std::string& sensor_type, std::string& result){

    std::string sql =
        "SELECT "
        "r.value,"
        "r.recorded_at "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "AND s.sensor_type='" + sensor_type + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    
    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {
        std::string* value = static_cast<std::string*>(ptr);
        *value =
        "{"
        "\"value\":\""+std::string(argv[0] ? argv[0] : "")+"\","
        "\"time\":\""+std::string(argv[1] ? argv[1] : "")+"\""
        "}";
        
        return 0;
    };

    char* err = nullptr;
    std::string json;
        
    sqlite3_exec(db, sql.c_str(), callback, &json, &err);
    
    if(!json.empty()){
        result = json;
        return true;
    }

    return false;
}

// ----------------------
// MQTT Helpers
// ----------------------

void publish_to_mqtt(struct mg_connection* c, const std::string& sensor_type, const std::string& sensor_id, const std::string& payload) {
    if (!c) return;

    std::string topic = sensor_type + "/" + sensor_id;
    
    struct mg_mqtt_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.topic = mg_str(topic.c_str());
    opts.message = mg_str(payload.c_str());
    opts.qos = 1;
    opts.retain = true;

    mg_mqtt_pub(c, &opts);
    
    // Explicitly print topic & payload being published to the broker
    std::cout << "[MQTT PUBLISH] Topic: " << topic << " | Payload: " << payload << std::endl;
}

void publish_all_latest_readings(struct mg_connection* c, sqlite3* db) {
    // SQL query using window function to get the latest reading per unique sensor_id and sensor_type
        
    std::string sql = 
        "WITH RankedReadings AS ("
            "SELECT "
                "s.sensor_id, "
                "s.sensor_type, "
                "r.value, "
                "r.recorded_at, "
                "ROW_NUMBER() OVER (PARTITION BY s.sensor_id, s.sensor_type ORDER BY r.recorded_at DESC) as rn "
            "FROM sensors s "
            "JOIN sensor_readings r ON s.sensor_id = r.sensor_id"
        ") "
        "SELECT sensor_id, sensor_type, value, recorded_at "
        "FROM RankedReadings "
        "WHERE rn = 1;";

    CallbackContext cb_ctx = { c };
    
    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {
        if (argc < 4 || !argv[0] || !argv[1] || !argv[2] || !argv[3]) return 0;

        CallbackContext* cb = static_cast<CallbackContext*>(ptr);
        std::string sensor_id = argv[0];
        std::string sensor_type = argv[1];
        std::string value = argv[2];
        std::string recorded_at = argv[3];

        std::string payload = "{\"value\":\"" + value + "\",\"time\":\"" + recorded_at + "\"}";
        
        std::cout << "[DEBUG] Preparing reading for Sensor ID: " << sensor_id 
                  << " (Type: " << sensor_type << ")" << std::endl;

        publish_to_mqtt(cb->conn, sensor_type, sensor_id, payload);
        return 0;
    };

    char* err = nullptr;
    if (sqlite3_exec(db, sql.c_str(), callback, &cb_ctx, &err) != SQLITE_OK) {
        std::cerr << "[ERROR] SQLite Error publishing latest readings: " << (err ? err : "unknown") << std::endl;
        if (err) sqlite3_free(err);
    }
}

// ----------------------
// MQTT Handler
// ----------------------

static void mqtt_handler(struct mg_connection *c, int ev, void *ev_data) {
    Context* ctx = static_cast<Context*>(c->fn_data);
    
    if (ev == MG_EV_CONNECT){
        std::cout << "[MQTT] INITIATING CONNECTION (TCP STAGE)" << std::endl;
    }
    else if (ev == MG_EV_MQTT_OPEN) {
        std::cout << "[MQTT] CONNECTION ESTABLISHED (MQTT STAGE)" << std::endl;
        
        // Trigger batch publishing of latest sensor records upon successful connection
        if (ctx && ctx->db) {
            publish_all_latest_readings(c, ctx->db);
        }
    } 
    else if (ev == MG_EV_MQTT_CMD) {
        struct mg_mqtt_message *mm = (struct mg_mqtt_message *) ev_data;        
        if (mm->cmd == MQTT_CMD_PUBACK) {
            ctx->pub_status = true;
            std::cout << "[MQTT] PUBLICATION SUCCESSFUL" << std::endl;
        }
    } else if (ev == MG_EV_ERROR){
        std::cout << "[MQTT ERROR] " << (char *) ev_data << std::endl;
    }
}

// ----------------------
// Http Handler
// ----------------------
void http_handler(struct mg_connection* c, int ev, void* ev_data){
    if(ev != MG_EV_HTTP_MSG)
        return;
        
    std::cout << "[DEBUG] REQUEST RECEIVED" << std::endl;

    struct mg_http_message* hm = (struct mg_http_message*)ev_data;
        
    char sensor_id[128] = {0};
    char sensor_type[128] = {0};
    mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
    mg_http_get_var(&hm->query, "sensor_type", sensor_type, sizeof(sensor_type));

    std::cout << "[DEBUG] QUERYING LOCAL CACHE" << std::endl;
    
    Context* ctx = static_cast<Context*>(c->fn_data);
    std::string result;
    std::string key = std::string(sensor_id) + "|" + std::string(sensor_type);
    if(read_cache(ctx->memc, key, cache_values_length, result)){
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", result.c_str());
        return;
    }
    
    std::cout << "[DEBUG] QUERYING LOCAL DB" << std::endl;
    
    sqlite3* db = (sqlite3*)ctx->db;
    if(query_local(db, sensor_id, sensor_type, result)){
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", result.c_str());
        write_cache(ctx->memc, key, result);
        std::cout << "[DEBUG] RESPONSE SENT" << std::endl;
    } else {
        mg_http_reply(c, 404, "", "SENSOR NOT FOUND");
        std::cout << "[DEBUG] SENSOR NOT FOUND" << std::endl;
    }
}

// ----------------------
// Main Program
// ----------------------
int main(int argc, char** argv){
    if (argc < 5) {
        std::cerr << "Usage: " << argv[0] << " <db_path> <memcached_host> <memcached_port> <mqtt_url>" << std::endl;
        return 1;
    }

    sqlite3* db;
    sqlite3_open(argv[1], &db);
    
    memcached_st* memc = memcached_create(NULL);
    memcached_return rc;
    
    memcached_server_st* servers = memcached_server_list_append(NULL, argv[2], std::stoi(argv[3]), &rc);
    rc = memcached_server_push(memc, servers);
    memcached_server_list_free(servers);

    if (rc != MEMCACHED_SUCCESS) {
        std::cerr << "[DEBUG] FAILED TO APPEND TO MEMCACHE SERVER: " << memcached_strerror(memc, rc) << std::endl;
        return 1;
    }
    
    rc = memcached_version(memc);

    if (rc == MEMCACHED_SUCCESS)
        std::cout << "[DEBUG] MEMCACHED CONNECTED\n";
    else
        std::cerr << "[DEBUG] MEMCACHED CONNECTION FAILED: " << memcached_strerror(memc, rc) << std::endl;
    
    Context ctx;
    ctx.db = db;
    ctx.memc = memc;
  
    struct mg_mgr mgr;
    mg_mgr_init(&mgr);
    
    std::string mqtt_url = "mqtt://" + std::string(argv[4]);
    struct mg_connection* mqtt_conn = mg_mqtt_connect(&mgr, mqtt_url.c_str(), NULL, mqtt_handler, &ctx);
    ctx.mqtt_conn = mqtt_conn;

    while(true)
        mg_mgr_poll(&mgr, 1000);

    mg_mgr_free(&mgr);
    sqlite3_close(db);

    return 0;
}
