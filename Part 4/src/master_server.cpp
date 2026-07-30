#include <iostream>
#include <fstream>
#include <map>
#include <vector>
#include <string>
#include <sqlite3.h>
#include <libmemcached/memcached.hpp>
#include "mongoose.h"
#include <chrono>
#include <net-snmp/net-snmp-config.h>
#include <net-snmp/net-snmp-includes.h>

struct QueryContext {
    bool* done;
    bool* found;
    std::string* response;
    std::string sensor_id;
};

struct Context {
    sqlite3* db;
    std::vector<std::string> slave_addresses;
    memcached_st* memc;
};

time_t expiration_seconds = 300;
size_t cache_values_length = 300;

// Function to get the latest reading of a specific sensor from a specific slave
std::string get_remote_sensor_value(const std::string& slave_host, std::string field_type, std::string sensor_id) {
    netsnmp_session session, *ss;
    netsnmp_pdu *pdu, *response = nullptr;

    std::string oid_str = ".1.3.6.1.4.1.99999." + field_type + "." + sensor_id;
    oid id[MAX_OID_LEN];
    size_t id_len = MAX_OID_LEN;


    if (!snmp_parse_oid(oid_str.c_str(), id, &id_len)) {
        return "ERROR: Invalid OID";
    }

    snmp_sess_init(&session);
    session.peername = strdup(slave_host.c_str());
    session.version = SNMP_VERSION_2c;
    session.community = (u_char *)"public";
    session.community_len = strlen((char *)session.community);
    session.timeout = 1000000; // 1 second timeout limit
    session.retries = 2;

    SOCK_STARTUP;
    ss = snmp_open(&session);
    if (!ss) {
        SOCK_CLEANUP;
        return "ERROR: Connection failed";
    }

    pdu = snmp_pdu_create(SNMP_MSG_GET);
    snmp_add_null_var(pdu, id, id_len);

    std::string result = "ERROR: Timeout / Network Unreachable";
    int status = snmp_synch_response(ss, pdu, &response);
    std::cout << "HIT4" << std::endl;            

    if (status == STAT_SUCCESS && response) {
        if (response->errstat == SNMP_ERR_NOERROR) {
            netsnmp_variable_list *vars = response->variables;
            std::cout << "HIT2" << std::endl;            
            // Check if the response type indicates a missing sensor instance
            if (vars->type == SNMP_NOSUCHINSTANCE || vars->type == SNMP_NOSUCHOBJECT) {
                std::cout << "HIT3" << std::endl;
                result = "NOT_FOUND";
            } else if (vars->type == ASN_OCTET_STR) {
                result = std::string((char *)vars->val.string, vars->val_len);
            }
        }
    }

    if (response) snmp_free_pdu(response);
    snmp_close(ss);
    SOCK_CLEANUP;

    return result;
}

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

bool query_local(sqlite3* db, const std::string& field_type, const std::string& sensor_id, std::string& result){

    std::string sql;
    if (field_type == "0"){
        sql = "SELECT "
        "s.sensor_name "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    }else if (field_type == "1"){
        sql = "SELECT "
        "s.location "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    }else if (field_type == "2"){
        sql =
        "SELECT "
        "r.value,"
        "r.recorded_at "
        "FROM sensors s "
        "JOIN sensor_readings r "
        "ON s.sensor_id=r.sensor_id "
        "WHERE s.sensor_id='" + sensor_id + "' "
        "ORDER BY r.recorded_at DESC "
        "LIMIT 1;";
    }
    
    auto callback = [](void* ptr, int argc, char** argv, char**) -> int {

        std::string* value = static_cast<std::string*>(ptr);
        *value =
        "{"
        "\"data\":\""+std::string(argv[0])+"\""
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

bool query_slave(const std::string& addr, const std::string field_type, const std::string sensor_id, std::string& response){
      
    std::string url = "http://" + addr;
        
    std::cout << "[DEBUG] QUERYING URL " + url << std::endl;

    bool done=false;
    bool found=false;
    mg_mgr local_mgr;
    mg_mgr_init(&local_mgr);
    std::cout << "HIT1" << std::endl;
    response = get_remote_sensor_value(addr, field_type, sensor_id); 
    return response != "NOT_FOUND";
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
    char field_type[128];
    struct mg_http_message* hm = (struct mg_http_message*) ev_data;
    mg_http_get_var(&hm->query, "sensor_id", sensor_id, sizeof(sensor_id));
    mg_http_get_var(&hm->query, "field_type", field_type, sizeof(field_type));

    std::cout << "[DEBUG] QURYING LOCAL CACHE FOR " << sensor_id << std::endl;
    
    Context* ctx = static_cast<Context*>(c->fn_data);
    std::string result;
    std::string key = std::string(sensor_id) + "|" + std::string(field_type);
    if(read_cache(ctx->memc, key, cache_values_length, result)){
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
        mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",("[DATA] "+result+"\n"+"[TIME] LOADING FROM MASTER CACHE:"        
        +duration+"us\n").c_str());
        return;
    }
     
    std::cout << "[DEBUG] QURYING LOCAL DB FOR " << sensor_id << std::endl;

    if(query_local(ctx->db, field_type, sensor_id, result)){
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
        mg_http_reply(c,200,"Content-Type: application/json\r\n","%s",("[DATA] "+result+"\n"+"[TIME] LOADING FROM MASTER DB:"        
        +duration+"us\n").c_str());
        write_cache(ctx->memc, key, result);
        return;
    }

    std::cout << "[DEBUG] QURYING OTHER NODES" << std::endl;

    for(std::string addr:ctx->slave_addresses){
        std::cout<< "[DEBUG] addr: " << addr << std::endl;
        if(query_slave(addr, field_type, sensor_id, result)){
            auto end = std::chrono::high_resolution_clock::now();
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

    sqlite3* db;
    sqlite3_open(std::string(argv[1]).c_str(),&db);
  
    memcached_st* memc = memcached_create(NULL);
    memcached_return rc;

    std::cout << "HIT1" << std::endl ;
    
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

    init_snmp("master_server");

    Context ctx;
    ctx.db=db;
    ctx.slave_addresses = {argv[5],argv[6]};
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
