#include <iostream>
#include <fstream>
#include <map>
#include <vector>
#include <string>
#include <sqlite3.h>
#include <libmemcached/memcached.hpp>
#include "mongoose.h"
#include <chrono>
#include <algorithm>
#include <cstring>

struct Context {
    bool sub_status = false;
    mg_connection* mqtt_connection = nullptr;
    std::string result;
    sqlite3* db = nullptr;
    memcached_st* memc = nullptr;
    std::string sensor_id;
    std::string sensor_type;
    std::vector<std::string> topics;

    bool contains(const std::string& target) const {
        return std::find(topics.begin(), topics.end(), target) != topics.end();
    }
    void add_topic(const std::string& topic) { topics.push_back(topic); }
};

time_t expiration_seconds = 300;
size_t cache_values_length = 300;

// ----------------------
// Read & Write Memcache
// ----------------------

bool read_cache(memcached_st* memc, std::string key, size_t value_length, std::string& retrieved_value) {
    uint32_t flags;
    memcached_return rc;
    char* rv = memcached_get(memc, key.c_str(), key.length(), &value_length, &flags, &rc);
    
    if (rv != nullptr) {
        retrieved_value = std::string(rv, value_length);
        free(rv);
    }

    if (rc == MEMCACHED_SUCCESS) {
        std::cout << "[DEBUG] CACHE READ SUCCESSFUL: " << retrieved_value << std::endl;
        return true;
    } else {
        std::cerr << "[DEBUG] CACHE READ FAILED: " << memcached_strerror(memc, rc) << std::endl;
        return false;
    }
}

bool write_cache(memcached_st* memc, std::string key, std::string value) {
    memcached_return rc = memcached_set(memc, key.c_str(), key.length(), value.c_str(), value.length(), expiration_seconds, 0);

    if (rc == MEMCACHED_SUCCESS) {
        std::cout << "[DEBUG] SUCCESSFULLY CACHED: " << key << std::endl;
        return true;
    } else {
        std::cerr << "[DEBUG] CACHING FAILED: " << memcached_strerror(memc, rc) << std::endl;
        return false;
    }   
}

// ----------------------
// Query & Write SQLite Database
// ----------------------

bool query_local(sqlite3* db, const std::string& sensor_id, std::string& result) {
    std::string sql =
        "SELECT value, recorded_at FROM sensor_readings "
        "WHERE sensor_id='" + sensor_id + "' "
        "ORDER BY recorded_at DESC "
        "LIMIT 1;";
    
    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {
        std::string* value = static_cast<std::string*>(ptr);
        *value =
        "{"
        "\"value\":" + std::string(argv[0] ? argv[0] : "\"\"") + ","
        "\"time\":\"" + std::string(argv[1] ? argv[1] : "") + "\""
        "}";
        
        return 0;
    };

    char* err = nullptr;
    std::string json;
        
    sqlite3_exec(db, sql.c_str(), callback, &json, &err);
    if (err) sqlite3_free(err);
    
    if (!json.empty()) {
        result = json;
        return true;
    }

    return false;
}

bool write_local_db(sqlite3* db, const std::string& topic, const std::string& payload) {
    size_t slash_pos = topic.find('/');
    if (slash_pos == std::string::npos) {
        std::cerr << "[DB ERROR] INVALID TOPIC FORMAT FOR DB INSERT: " << topic << std::endl;
        return false;
    }

    std::string sensor_id = topic.substr(slash_pos + 1);

    // 1. Fetch pointer from mg_json_get_str (takes only 2 arguments)
    struct mg_str json_buf = mg_str(payload.c_str());
    char* recorded_at = mg_json_get_str(json_buf, "$.time");

    // 2. Choose query based on whether recorded_at was found
    std::string sql;
    if (recorded_at != nullptr) {
        sql = "INSERT INTO sensor_readings (sensor_id, value, recorded_at, created_at) "
              "VALUES (?, ?, ?, DATETIME('now'));";
    } else {
        sql = "INSERT INTO sensor_readings (sensor_id, value, recorded_at, created_at) "
              "VALUES (?, ?, DATETIME('now'), DATETIME('now'));";
    }

    sqlite3_stmt* stmt;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB ERROR] FAILED TO PREPARE STATEMENT: " << sqlite3_errmsg(db) << std::endl;
        if (recorded_at) free(recorded_at);
        return false;
    }

    sqlite3_bind_text(stmt, 1, sensor_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, payload.c_str(), -1, SQLITE_TRANSIENT);
    
    if (recorded_at != nullptr) {
        sqlite3_bind_text(stmt, 3, recorded_at, -1, SQLITE_TRANSIENT);
    }

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        std::cerr << "[DB ERROR] FAILED TO INSERT READING: " << sqlite3_errmsg(db) << std::endl;
        sqlite3_finalize(stmt);
        if (recorded_at) free(recorded_at);
        return false;
    }

    sqlite3_finalize(stmt);
    
    // 3. Clean up the memory allocated by Mongoose
    if (recorded_at != nullptr) {
        free(recorded_at);
    }

    std::cout << "[DEBUG] SUCCESSFULLY SAVED TO DB: " << topic << std::endl;
    return true;
}

// ----------------------
// MQTT Handler
// ----------------------

static void mqtt_handler(struct mg_connection *c, int ev, void *ev_data) {
    Context* ctx = static_cast<Context*>(c->fn_data);
    
    if (ev == MG_EV_CONNECT) {
        std::cout << "[MQTT] INITIATING CONNECTION (TCP STAGE)" << std::endl;
    }
    else if (ev == MG_EV_MQTT_OPEN) {
        std::cout << "[MQTT] CONNECTION ESTABLISHED (MQTT STAGE)" << std::endl;
    } 
    else if (ev == MG_EV_MQTT_CMD) {
        struct mg_mqtt_message *mm = (struct mg_mqtt_message *) ev_data;        
        if (mm->cmd == MQTT_CMD_SUBACK) {
            ctx->sub_status = true;
            std::cout << "[MQTT] SUBSCRIPTION SUCCESSFUL" << std::endl;
        }
    }
    else if (ev == MG_EV_MQTT_MSG) {
        struct mg_mqtt_message *mm = (struct mg_mqtt_message *) ev_data;
        
        std::string topic(mm->topic.buf, mm->topic.len);
        std::string payload(mm->data.buf, mm->data.len);
        
        write_cache(ctx->memc, topic, payload);
        write_local_db(ctx->db, topic, payload);

        std::cout << "[MQTT] PAYLOAD RECEIVED FOR TOPIC " << topic << ": " << payload << std::endl;
        
    } else if (ev == MG_EV_ERROR) {
        std::cout << "[MQTT ERROR] " << (char *) ev_data << std::endl;
    }
}

// ----------------------
// HTTP Helpers & Handler
// ----------------------

bool subscribe_topic(Context* ctx, const std::string& topic, int timeout_ms = 2000) {
    struct mg_mqtt_opts opts = {.topic = mg_str(topic.c_str()), .qos = 1, .retain=true};
    mg_mqtt_sub(ctx->mqtt_connection, &opts);
    
    ctx->sub_status = false;

    auto start = std::chrono::steady_clock::now();
    while (!ctx->sub_status) {
        mg_mgr_poll(ctx->mqtt_connection->mgr, 10);

        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start
        ).count();
        
        if (elapsed > timeout_ms) {
            std::cerr << "[MQTT] SUBSCRIPTION TIMED OUT FOR TOPIC: " << topic << std::endl;
            return false;
        }
    }

    ctx->sub_status = false;
    return true;
}

void wait_for_mqtt_message(Context* ctx, const std::string& key, int max_wait_ms = 500) {
    auto start = std::chrono::steady_clock::now();
    std::string dummy;

    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start).count() < max_wait_ms) {
        
        mg_mgr_poll(ctx->mqtt_connection->mgr, 10);
        
        if (read_cache(ctx->memc, key, cache_values_length, dummy)) {
            break;
        }
    }
}

void http_handler(struct mg_connection* c, int ev, void* ev_data) {
    if (ev != MG_EV_HTTP_MSG)
        return;
        
    Context* ctx = static_cast<Context*>(c->fn_data);
    std::cout << "[DEBUG] HTTP REQUEST RECEIVED" << std::endl;
    
    auto start = std::chrono::high_resolution_clock::now();

    char sensor_id[128] = {0};
    char sensor_type[128] = {0};
    struct mg_http_message* hm = (struct mg_http_message*) ev_data;
    
    mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
    mg_http_get_var(&hm->query, "sensor_type", sensor_type, sizeof(sensor_type));
    
    ctx->sensor_id = std::string(sensor_id);
    ctx->sensor_type = std::string(sensor_type);
    
    std::string key = std::string(sensor_type) + "/" + std::string(sensor_id);
    
    if (!ctx->contains(key)) {
        std::cout << "[DEBUG] SUBSCRIBING TO: " << key << std::endl;
        if (subscribe_topic(ctx, key)) {
            ctx->add_topic(key);
            wait_for_mqtt_message(ctx, key, 500);
        } else {
            std::cout << "[DEBUG] SUBSCRIPTION FAILED OR TIMED OUT" << std::endl;
        }   
    }
    
    std::cout << "[DEBUG] QUERYING LOCAL CACHE FOR " << key << std::endl;
    if (read_cache(ctx->memc, key, cache_values_length, ctx->result)) {
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
        
        std::string response = "{\"data\":" + ctx->result + ",\"load_time_us\":" + duration + ",\"source\":\"CACHE\"}\n";
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", response.c_str());
        return;
    }
     
    std::cout << "[DEBUG] QUERYING LOCAL DB FOR " << key << std::endl;
    if (query_local(ctx->db, sensor_id, ctx->result)) {
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
        
        write_cache(ctx->memc, key, ctx->result);
        
        std::string response = "{\"data\":" + ctx->result + ",\"load_time_us\":" + duration + ",\"source\":\"DB\"}\n";
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", response.c_str());
        return;
    }

    mg_http_reply(c, 404, "Content-Type: application/json\r\n", "{\"error\":\"SENSOR NOT FOUND\"}\n");
}

// ----------------------
// Main
// ----------------------

int main(int argc, char** argv) {
    if (argc < 6) {
        std::cerr << "Usage: " << argv[0] << " <db_path> <http_addr> <memcached_host> <memcached_port> <mqtt_url>" << std::endl;
        return 1;
    }

    sqlite3* db;
    sqlite3_open(argv[1], &db);
      
    memcached_st* memc = memcached_create(NULL);
    memcached_return rc;
    
    memcached_server_st* servers = memcached_server_list_append(NULL, argv[3], std::stoi(argv[4]), &rc);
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
    
    mg_mgr mqtt_mgr;
    mg_mgr_init(&mqtt_mgr);
        
    Context ctx;
    ctx.db = db;
    ctx.memc = memc;

    std::string mqtt_url = "mqtt://" + std::string(argv[5]);
    struct mg_connection* mqtt_listener = mg_mqtt_connect(&mqtt_mgr, mqtt_url.c_str(), NULL, mqtt_handler, &ctx);
  
    if (mqtt_listener == nullptr) {
        std::cout << "FAILED TO CONNECT TO MQTT SERVER" << std::endl;
        return 1;
    }

    ctx.mqtt_connection = mqtt_listener;
    
    mg_mgr http_mgr;
    mg_mgr_init(&http_mgr);
    std::string address = "http://" + std::string(argv[2]);
    struct mg_connection* http_listener = mg_http_listen(&http_mgr, address.c_str(), http_handler, &ctx);

    if (http_listener == nullptr) {
        std::cout << "FAILED TO START HTTP SERVER ON " << address << std::endl;
        return 1;
    }

    std::cout << "[DEBUG] MASTER HTTP SERVER LISTENING ON " << argv[2] << std::endl;

    while (true) {
        mg_mgr_poll(&http_mgr, 100);
        mg_mgr_poll(&mqtt_mgr, 100);
    }
        
    mg_mgr_free(&mqtt_mgr);
    mg_mgr_free(&http_mgr);
    sqlite3_close(db);
    memcached_free(memc);

    return 0;
}
