  #include "mongoose.h"
  #include <iostream>
  #include <fstream>
  #include <string>
  #include <map>  
  #include <cstring>
  #include <sqlite3.h>
  #include <algorithm>

bool query_local(sqlite3* db, const std::string& sensor_id, const std::string& sensor_type, std::string& result){

  std::cout << "[DEBUG] " << sensor_id << " " << sensor_type << std::endl;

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
        "\"value\":\""+std::string(argv[0])+"\","
        "\"time\":\""+std::string(argv[1])+"\""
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

  void http_handler(struct mg_connection* c, int ev, void* ev_data){

      //std::cout << "[DEBUG] EV: " << ev << std::endl;
      //std::cout<< "[DEBUG] MG_EV_HTTP_MSG: " << MG_EV_HTTP_MSG << std::endl;

      if(ev != MG_EV_HTTP_MSG)
          return;
          
      std::cout << "[DEBUG] REQUEST RECEIVED" << std::endl;

      struct mg_http_message* hm = (struct mg_http_message*)ev_data;
          
      std::cout << "[DEBUG] MESSAGE EXTRACTED" << std::endl;

      char sensor_id[128];
      char sensor_type[128];
      mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
      mg_http_get_var(&hm->query, "sensor_type", sensor_type, sizeof(sensor_type));
    
      std::cout << "[DEBUG] QUERYING LOCAL DB" << std::endl;
      
      sqlite3* db = (sqlite3*)c->mgr->userdata;
      std::string result;
      if(query_local(db, sensor_id, sensor_type, result)){
          mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", (result+"\n").c_str());
          std::cout << "[DEBUG] RESPONSE SENT" << std::endl;
      }else{
          mg_http_reply(c, 404, "", "Sensor not found");
          std::cout << "[DEBUG] Sensor not found" << std::endl;
      }
      
  }

  int main(int argc, char** argv){
      sqlite3* db;
      sqlite3_open(std::string(argv[1]).c_str(),&db);

      struct mg_mgr mgr;
      mg_mgr_init(&mgr);
      mg_log_set(MG_LL_DEBUG);
      mgr.userdata = db;
      std::string address = "http://" + std::string(argv[2]);
      struct mg_connection* listener = mg_http_listen(&mgr, address.c_str(), http_handler, NULL);        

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
