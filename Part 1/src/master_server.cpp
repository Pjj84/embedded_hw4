#include <iostream>
#include <fstream>
#include <map>
#include <vector>
#include <string>
#include <sqlite3.h>
#include "mongoose.h"

struct QueryContext {
    bool* done;
    bool* found;
    std::string* response;
    std::string sensor_id;
    std::string sensor_type;
};

struct Context {
    sqlite3* db;
    std::vector<std::string> slave_addresses;
};


// ----------------------
// Query local database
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

// ----------------------
// Query slave using HTTP
// ----------------------

static void slave_query_handler(struct mg_connection* c, int ev, void* ev_data){
    QueryContext* qctx = (QueryContext*) c->fn_data;
    
    //std::cout << "[DEBUG] EV: " << ev << std::endl;
          
    if (ev == MG_EV_CLOSE)
        *(qctx->done) = true;

    if(ev == MG_EV_CONNECT){
        std::cout << "[DEBUG] Connected to slave\n";
        mg_printf(c, "GET /?sensor_id=%s&sensor_type=%s HTTP/1.1\r\n"
                  "Host: %s\r\n"
                 "User-Agent: Mongoose-Master\r\n"
                 "\r\n", 
                 qctx->sensor_id.c_str(),qctx->sensor_type.c_str(),"localhost");  
        }
        
    if(ev == MG_EV_HTTP_MSG){
    
        auto* hm = (struct mg_http_message*)ev_data;

        std::string body(hm->body.buf, hm->body.len);

        std::cout << "[DEBUG] Slave response: " << body << std::endl;

        if(body.find("Sensor not found") == std::string::npos){
            *(qctx->response) = body;
            *(qctx->found) = true;
        }

        *(qctx->done) = true;
        c->is_resp = 0;
    }
    
}

bool query_slave(const std::string& addr, const std::string sensor_id, const std::string sensor_type, std::string& response){
      
    std::string url = "http://" + addr;
        
    std::cout << "[DEBUG] QUERYING URL " + url << std::endl;

    bool done=false;
    bool found=false;
    mg_mgr local_mgr;
    mg_mgr_init(&local_mgr);
    QueryContext qctx { &done, &found, &response, sensor_id, sensor_type};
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

    char sensor_id[128];
    char sensor_type[128];
    struct mg_http_message* hm = (struct mg_http_message*) ev_data;
    mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
    mg_http_get_var(&hm->query, "sensor_type", sensor_type, sizeof(sensor_type));
    
    std::cout << "[DEBUG] QURYING LOCAL DB" << std::endl;

    std::string result;
    Context* ctx = static_cast<Context*>(c->fn_data);
    if(query_local(ctx->db, sensor_id, sensor_type, result)){
        mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",(result+"\n").c_str());
        return;
    }

    std::cout << "[DEBUG] QURYING OTHER NODES" << std::endl;

    for(std::string addr:ctx->slave_addresses){
        std::cout<< "[DEBUG] addr: " << addr << std::endl;
        if(query_slave(addr, sensor_id, sensor_type, result)){
            mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",result.c_str());
            return;
        }
        }

    mg_http_reply(c,404,"","Sensor not found\n");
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

    Context ctx;
    ctx.db=db;
    ctx.slave_addresses = {argv[3],argv[4]};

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


  std::cout << "test" << std::endl;

    std::cout
        << "Master HTTP server listening on "
        << std::string(argv[1])
        << std::endl;

    while(true)
        mg_mgr_poll(&mgr,1000);
        
    mg_mgr_free(&mgr);
    sqlite3_close(db);

    return 0;
}
