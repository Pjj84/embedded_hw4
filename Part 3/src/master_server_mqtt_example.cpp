#include "mongoose.h"
#include <iostream>
#include <string>

// Target the working raw TCP MQTT port discovered by curl
static const char *s_url = "mqtt://172.20.0.8:8007";

static void fn(struct mg_connection *c, int ev, void *ev_data) {
    switch (ev) {
        case MG_EV_CONNECT: {
           std::cout << "[TCP] Connected! Negotiating MQTT handshake...\n";
            break;
        }

        case MG_EV_MQTT_OPEN: {
            std::cout << "[MQTT] Session fully established!\n";
            
            // Subscribe now that the session is officially open
            struct mg_mqtt_opts sub_opts = {.topic = mg_str("test/topic")};
            mg_mqtt_sub(c, &sub_opts);
            std::cout << "[MQTT] Subscribed to 'test/topic'\n";

            // Publish a test message to ourselves
            struct mg_mqtt_opts pub_opts = {.topic = mg_str("test/topic"), .message = mg_str("Hello from Mongoose!")};
            mg_mqtt_pub(c, &pub_opts);
            std::cout << "[MQTT] Sent broadcast packet\n";
            break;
        }

        case MG_EV_MQTT_MSG: {
            struct mg_mqtt_message *mm = (struct mg_mqtt_message *) ev_data;
            std::cout << "[MQTT] Received Message on Topic '" << std::string(mm->topic.buf, mm->topic.len) << "': "
                      << std::string(mm->data.buf, mm->data.len)
                      << std::endl;
            break;
        }

        case MG_EV_ERROR: {
            std::cout << "[MONGOOSE ERROR] " << (char *)ev_data << std::endl;
            break;
        }
        
        case MG_EV_CLOSE: {
            std::cout << "[TCP] Socket closed\n";
        }
    }
}

int main() {
    struct mg_mgr mgr;
    mg_log_set(MG_LL_DEBUG);
    mg_mgr_init(&mgr);

    std::cout << "Connecting to MQTT Broker at " << s_url << "...\n";
    
    struct mg_mqtt_opts opts = {};
    opts.reconnect = true; // Enable automatic reconnect on disconnect or failure
    struct mg_connection *c = mg_mqtt_connect(&mgr, s_url, &opts, fn, NULL);

    if (c == nullptr) {
        std::cerr << "Failed to initialize connection structure.\n";
        return 1;
    }

    // Drive the loop
    for (;;) {
        mg_mgr_poll(&mgr, 100);
    }

    mg_mgr_free(&mgr);
    return 0;
}
