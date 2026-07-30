#include <iostream>
#include <fstream>
#include <map>
#include <vector>
#include <string>
#include <sqlite3.h>
#include <libmemcached/memcached.hpp>
#include "mongoose.h"
#include <chrono>

struct QueryContext {
    bool* done;
    bool* found;
    std::string* response;
    std::string sensor_id;
    std::string sensor_name;
    std::string date;
};

struct Context {
    sqlite3* db;
    std::vector<std::string> slave_addresses;
    memcached_st* memc;
};

struct CallbackContext {
        std::string* data;
        int rows_found = false;
    };

time_t expiration_seconds = 300;
size_t cache_values_length = 300;

// ----------------------
// Helper Functions
// ----------------------

std::string extract_value(const std::string& input, const std::string key) {
    std::string formatted_key = "\"" + key + "\":\"";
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
// Query local database
// ----------------------

bool query_local(sqlite3* db, const std::string& sensor_id, const std::string& sensor_name, const std::string& date, std::string& data){
        
    std::string sql =
        "SELECT "
        "r.value,"
        "r.recorded_at "
        "FROM sensor_readings r "
        "WHERE r.sensor_id='" + sensor_id + "' "
        "AND DATE(r.recorded_at)='" + date + "' "
        "ORDER BY r.recorded_at DESC ";
        
    std::cout << "date: " << date << std::endl;
    
    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {
      auto* cb_data = static_cast<CallbackContext*>(ptr);
      cb_data->rows_found = true;
      std::string* data = cb_data->data;
      
      std::cout << "HIT0" << std::endl;

      // If the array already has elements (not empty/just '['), add a comma separator
      if (!data->empty() && data->back() != '[') {
          *data += ",";
      }

      // Handle potential null values safely
      std::string val = (argv[0] ? argv[0] : "");
      std::string time = (argv[1] ? argv[1] : "");
      
      std::cout << "val: " << val << std::endl;
      std::cout << "time: " << time << std::endl;

      // Append the current row as a JSON object
      *data += "{"
                    "\"value\":\"" + val + "\","
                    "\"time\":\"" + time + "\""
                    "}";
                  
      return 0;
    };

    char* err = nullptr;
    data += "[";
    CallbackContext cb_ctx{&data};

    int rc = sqlite3_exec(db, sql.c_str(), callback, &cb_ctx, &err);

    if (rc != SQLITE_OK) {
        sqlite3_free(err);
        return false;
    } else {
        data = *cb_ctx.data + "]";
    }
    
    return cb_ctx.rows_found;
}

// ----------------------
// Query slave using HTTP
// ----------------------

static void slave_query_handler(struct mg_connection* c, int ev, void* ev_data){
    QueryContext* qctx = (QueryContext*) c->fn_data;
    
    //std::cout << "[DEBUG] EV: " << ev << std::endl;
          
    if (ev == MG_EV_CLOSE)
        *(qctx->done) = true;

    if(ev == MG_EV_CONNECT){
        std::cout << "[DEBUG] CONNECTED TO SLAVE\n";
        mg_printf(c, "GET /?sensor_id=%s&sensor_name=%s&date=%s HTTP/1.1\r\n"
                  "Host: %s\r\n"
                 "User-Agent: Mongoose-Master\r\n"
                 "\r\n", 
                 qctx->sensor_id.c_str(), qctx->sensor_name.c_str(), qctx->date.c_str(),  "localhost");  
        }
        
    if(ev == MG_EV_HTTP_MSG){
    
        auto* hm = (struct mg_http_message*)ev_data;
        std::string body(hm->body.buf, hm->body.len);

        std::cout << "[DEBUG] SLAVE RESPONSE: " << body << std::endl;

        if(body.find("SENSOR NOT FOUND") == std::string::npos){
            *(qctx->response) = body;
            *(qctx->found) = true;
        }

        *(qctx->done) = true;
        c->is_resp = 0;
    }
    
}

bool query_slave(const std::string& addr, const std::string sensor_id, const std::string sensor_name, const std::string date, std::string& response){
      
    std::string url = "http://" + addr;
        
    std::cout << "[DEBUG] QUERYING URL " + url << std::endl;

    bool done=false;
    bool found=false;
    mg_mgr local_mgr;
    mg_mgr_init(&local_mgr);
    QueryContext qctx { &done, &found, &response, sensor_id, sensor_name, date};
    struct mg_connection* slave_connection = mg_http_connect(&local_mgr, url.c_str(), slave_query_handler, &qctx);

    if (slave_connection == nullptr){
        mg_mgr_free(&local_mgr);
        return false;
    }

    while(!done)
        mg_mgr_poll(&local_mgr,100);
            
    mg_mgr_free(&local_mgr);        
    return found;
}

// ----------------------
// HTTP handler
// ----------------------

void http_handler(struct mg_connection* c, int ev, void* ev_data){

    if (ev != MG_EV_HTTP_MSG)
        return;

    std::cout << "[DEBUG] HTTP REQUEST RECEIVED" << std::endl;
    
    auto start = std::chrono::high_resolution_clock::now();

    char sensor_id[128];
    char sensor_name[128];
    char date[128];
    struct mg_http_message* hm = (struct mg_http_message*) ev_data;
    mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
    mg_http_get_var(&hm->query, "sensor_name", sensor_name, sizeof(sensor_name));
    mg_http_get_var(&hm->query, "date", date, sizeof(date));
    
    Context* ctx = static_cast<Context*>(c->fn_data);
    std::string key = std::string(sensor_id) + "|" + std::string(sensor_name) + "|" + std::string(date);
    std::string result =
                  "{"
                  "\"sensor_id\":\"" + std::string(sensor_id) + "\","
                  "\"sensor_name\":\"" + std::string(sensor_name) + "\","
                  "\"date\":\"" + std::string(date) + "\",";
    std::string fetched_data;

    std::cout << "[DEBUG] QURYING LOCAL CACHE FOR " << sensor_id << std::endl;
    
    if(read_cache(ctx->memc, key, cache_values_length, fetched_data)){
        std::cout << "HERE 0" << std::endl;
        auto end = std::chrono::high_resolution_clock::now();
        result += "\"values\":" + fetched_data + "}";
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
        mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",("[DATA] "+result+"\n"+"[TIME] LOADING FROM MASTER CACHE:"        
        +duration+"us\n").c_str());
        return;
    }
     
    std::cout << "[DEBUG] QURYING LOCAL DB FOR " << sensor_id << std::endl;

    if(query_local(ctx->db,sensor_id, sensor_name, date, fetched_data)){
        std::cout << "HERE 0" << std::endl;
        auto end = std::chrono::high_resolution_clock::now();
        result += "\"values\":" + fetched_data + "}";
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
        mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",("[DATA] "+result+"\n"+"[TIME] LOADING FROM MASTER DB:"        
        +duration+"us\n").c_str());
        write_cache(ctx->memc, key, result);
        return;
    }

    std::cout << "[DEBUG] QURYING OTHER NODES" << std::endl;

    for(std::string addr:ctx->slave_addresses){
        std::cout<< "[DEBUG] addr: " << addr << std::endl;
        if(query_slave(addr, sensor_id, sensor_name, date, fetched_data)){
            auto end = std::chrono::high_resolution_clock::now();
            result += "\"values\":" + fetched_data + "}";
            auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
            mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",("[DATA] "+result+"\n"+"[TIME] LOADING FROM OTHER NODES:"        
              +duration+"us\n").c_str());
              write_cache(ctx->memc, key, result);
            return;
        }
    }

    mg_http_reply(c,404,"","[ERROR] SENSOR NOT FOUND \n");
}


// ----------------------
// Main
// ----------------------

int main(int argc, char** argv){

    // argv[1] = MASTER_IP:LOCAL_PORT
    // argv[2] = SLAVE1_IP:LOCAL_PORT
    // argv[3] = SLAVE2_IP:LOCAL_PORT

    sqlite3* db;
    sqlite3_open(std::string(argv[1]).c_str(),&db);
  
    memcached_st* memc = memcached_create(NULL);
    memcached_return rc;
    
    memcached_server_st* servers = memcached_server_list_append(NULL, std::string(argv[5]).c_str(), std::stoi(argv[6]), &rc);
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
    ctx.db=db;
    ctx.slave_addresses = {argv[3],argv[4]};
    ctx.memc = memc;

    mg_mgr mgr;
    mg_mgr_init(&mgr);
    std::string address = "http://" + std::string(argv[2]);
    struct mg_connection* listener = mg_http_listen( &mgr, address.c_str(), http_handler, &ctx);

    if(listener == nullptr){
        std::cerr
            << "Failed to start HTTP server on "
            << address
            << std::endl;
        return 1;
    }


    std::cout
        << "[DEBUG] MASTER HTTP SERVER LISTENING ON"
        << std::string(argv[2])
        << std::endl;

    while(true)
        mg_mgr_poll(&mgr,1000);
        
    mg_mgr_free(&mgr);
    sqlite3_close(db);
    memcached_free(memc);

    return 0;
}
