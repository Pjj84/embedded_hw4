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
// Query Local Database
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
// Http Handler
// ----------------------
void http_handler(struct mg_connection* c, int ev, void* ev_data){

      //std::cout << "[DEBUG] EV: " << ev << std::endl;
      //std::cout<< "[DEBUG] MG_EV_HTTP_MSG: " << MG_EV_HTTP_MSG << std::endl;

      if(ev != MG_EV_HTTP_MSG)
          return;
          
      std::cout << "[DEBUG] REQUEST RECEIVED" << std::endl;

      struct mg_http_message* hm = (struct mg_http_message*)ev_data;
          
      char sensor_id[128];
      char sensor_name[128];
      char date[128];
      mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
      mg_http_get_var(&hm->query, "sensor_name", sensor_name, sizeof(sensor_name));
      mg_http_get_var(&hm->query, "date", date, sizeof(date));

      std::cout << "[DEBUG] QUERYING LOCAL CACHE" << std::endl;
      
      Context* ctx = static_cast<Context*>(c->fn_data);
      std::string key = std::string(sensor_id) + "|" + std::string(sensor_name) + "|" + std::string(date);
      std::string result;
      
      if(read_cache(ctx->memc, key, cache_values_length, result)){
          mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",result.c_str());
          return;
      }
      
      std::cout << "[DEBUG] QUERYING LOCAL DB" << std::endl;
      
      sqlite3* db = (sqlite3*)ctx->db;
      if(query_local(db, sensor_id, sensor_name, date, result)){
          mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", result.c_str());
          write_cache(ctx->memc, key, result);
          std::cout << "[DEBUG] RESPONSE SENT" << std::endl;
      }else{
          mg_http_reply(c, 404, "", "SENSOR NOT FOUND");
          std::cout << "[DEBUG] SENSOR NOT FOUND" << std::endl;
      }
      
  }
  
  
// ----------------------
// Main Program
// ----------------------
int main(int argc, char** argv){
      sqlite3* db;
      sqlite3_open(std::string(argv[1]).c_str(),&db);
      
      memcached_st* memc = memcached_create(NULL);
      memcached_return rc;
      
      memcached_server_st* servers = memcached_server_list_append(NULL, std::string(argv[3]).c_str(), std::stoi(argv[4]), &rc);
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
      
      std::string address = "http://" + std::string(argv[2]);
      struct mg_connection* listener = mg_http_listen(&mgr, address.c_str(), http_handler, &ctx);        

      if(listener == nullptr){
          std::cout << "Failed to start HTTP server" << std::endl;
          return 1;
      }

      std::cout << "Slave HTTP server listening on 8000" << std::endl;

      while(true)
          mg_mgr_poll(&mgr,1000);

      mg_mgr_free(&mgr);
      sqlite3_close(db);

      return 0;
  }
