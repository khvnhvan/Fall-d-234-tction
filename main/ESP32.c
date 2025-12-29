#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "driver/i2c.h"
#include "esp_http_server.h"
#include "mqtt_client.h" 
#include "driver/gpio.h"

// --- CẤU HÌNH MQTT ---
#define MQTT_BROKER_URI     "mqtt://10.13.69.30:1883"

// --- CẤU HÌNH MPU6050 ---
#define I2C_MASTER_SCL_IO           22
#define I2C_MASTER_SDA_IO           21
#define I2C_MASTER_NUM              0
#define I2C_MASTER_FREQ_HZ          400000
#define MPU6050_ADDR                0x68
#define FALL_THRESHOLD_G            2.3 
#define MPU6050_SCALE_FACTOR_2G     16384.0

static const char *TAG = "SMART_SYSTEM";
static bool is_fall_detected = false;
esp_mqtt_client_handle_t mqtt_client = NULL; // Biến quản lý MQTT
char current_ssid[32] = {0};
char current_pass[64] = {0};

// --- SỰ KIỆN WIFI ---
static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

//XỬ LÝ MQTT (GỬI DỮ LIỆU)
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT: DA KET NOI SERVER!");
        esp_mqtt_client_publish(mqtt_client, "canhbao/trangthai", "Thiet bi Online", 0, 1, 0);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "MQTT: MAT KET NOI");
        break;
    default: break;
    }
}

void mqtt_app_start(void) {
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = MQTT_BROKER_URI,
    };
    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);
}

//XỬ LÝ WIFI (STATION & AP)
static void event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        esp_wifi_connect(); // Tự kết nối lại nếu mất mạng
        ESP_LOGI(TAG, "Dang thu ket noi lai Wifi...");
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Da co IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        // Có mạng rồi thì bật MQTT
        mqtt_app_start();
    }
}

// Hàm khởi tạo Wifi Station (Kết nối Wifi nhà)
void wifi_init_sta(char* ssid, char* pass) {
    s_wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {
        .sta = { .threshold.authmode = WIFI_AUTH_WPA2_PSK },
    };
    strcpy((char*)wifi_config.sta.ssid, ssid);
    strcpy((char*)wifi_config.sta.password, pass);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// Hàm khởi tạo Wifi AP (Phát Wifi để cấu hình)
void wifi_init_softap_config(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = "CAU_HINH_THIET_BI",
            .ssid_len = strlen("CAU_HINH_THIET_BI"),
            .password = "12345678",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA_WPA2_PSK
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Che do cau hinh: Wifi CAU_HINH_THIET_BI");
}

//WEB SERVER 
// --- TRANG CẤU HÌNH (Hiện khi chưa có Wifi) ---
const char* config_html = 
"<!DOCTYPE html><html><body><h2>NHAP WIFI NHA BAN</h2>"
"<form action='/save' method='POST'>"
"Ten Wifi: <input type='text' name='ssid'><br>"
"Mat khau: <input type='text' name='pass'><br><br>"
"<input type='submit' value='LUU CAU HINH'></form></body></html>";

static esp_err_t config_page_handler(httpd_req_t *req) {
    httpd_resp_send(req, config_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t save_wifi_handler(httpd_req_t *req) {
    char buf[100];
    int remaining = req->content_len;
    if (remaining >= sizeof(buf)) remaining = sizeof(buf) - 1;
    httpd_req_recv(req, buf, remaining);
    buf[remaining] = '\0';

    // Parse SSID và Pass đơn giản
    char *ssid_ptr = strstr(buf, "ssid=") + 5;
    char *pass_ptr = strstr(buf, "&pass=") + 6;
    *strstr(buf, "&pass=") = '\0'; 

    // Lưu vào NVS
    nvs_handle_t nvs;
    nvs_open("storage", NVS_READWRITE, &nvs);
    nvs_set_str(nvs, "ssid", ssid_ptr);
    nvs_set_str(nvs, "pass", pass_ptr);
    nvs_commit(nvs);
    nvs_close(nvs);

    httpd_resp_send(req, "Da luu! Dang khoi dong lai...", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(2000 / portTICK_PERIOD_MS);
    esp_restart();
    return ESP_OK;
}

// --- TRANG GIÁM SÁT (Hiện khi ĐÃ có Wifi) ---
const char* status_html = 
"<!DOCTYPE html><html><head><meta charset='UTF-8'>"
"<meta http-equiv='refresh' content='1'></head>"
"<body><h1>GIAM SAT TAI BIEN</h1>"
"<h2 id='st'>DANG TAI...</h2>"
"<script>"
"fetch('/status').then(r=>r.json()).then(d=>{"
"document.getElementById('st').innerHTML=d.fall?'⚠️ CANH BAO NGA!':'✅ BINH THUONG';"
"document.body.style.backgroundColor=d.fall?'red':'lightgreen';"
"});</script>"
"<form action='/clear' method='POST'><button>XOA NVS (RESET WIFI)</button></form>"
"</body></html>";

static esp_err_t root_get_handler(httpd_req_t *req) {
    httpd_resp_send(req, status_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t status_get_handler(httpd_req_t *req) {
    char json[64];
    sprintf(json, "{\"fall\": %s}", is_fall_detected ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, strlen(json));
    return ESP_OK;
}

static esp_err_t clear_nvs_handler(httpd_req_t *req) {
    nvs_flash_erase(); // Xóa sạch bộ nhớ
    nvs_flash_init();
    httpd_resp_send(req, "Da xoa Wifi! Hay ket noi lai vao AP CAU_HINH...", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(2000 / portTICK_PERIOD_MS);
    esp_restart();
    return ESP_OK;
}

// Khởi động Web Server 
void start_webserver(bool is_config_mode) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) == ESP_OK) {
        if (is_config_mode) {
            // Chế độ cấu hình
            httpd_uri_t u1 = { .uri = "/", .method = HTTP_GET, .handler = config_page_handler };
            httpd_register_uri_handler(server, &u1);
            httpd_uri_t u2 = { .uri = "/save", .method = HTTP_POST, .handler = save_wifi_handler };
            httpd_register_uri_handler(server, &u2);
        } else {
            // Chế độ giám sát
            httpd_uri_t u1 = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
            httpd_register_uri_handler(server, &u1);
            httpd_uri_t u2 = { .uri = "/status", .method = HTTP_GET, .handler = status_get_handler };
            httpd_register_uri_handler(server, &u2);
            httpd_uri_t u3 = { .uri = "/clear", .method = HTTP_POST, .handler = clear_nvs_handler };
            httpd_register_uri_handler(server, &u3);
        }
    }
}

//MPU6050 & MAIN TASK
static void mpu6050_init() {
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
    };
    i2c_param_config(I2C_MASTER_NUM, &conf);
    i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0);

    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (MPU6050_ADDR << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, 0x6B, true);
    i2c_master_write_byte(cmd, 0x00, true);
    i2c_master_stop(cmd);
    i2c_master_cmd_begin(I2C_MASTER_NUM, cmd, 1000 / portTICK_PERIOD_MS);
    i2c_cmd_link_delete(cmd);
}

void mpu_task(void *pvParameters) {
    uint8_t data[6];
    int16_t r_ax, r_ay, r_az;
    double vector_sum;
    int button_hold_time = 0; // Biến đếm thời gian giữ nút

    while (1) {
        //KIỂM TRA NÚT BOOT (RESET WIFI) 
        if (gpio_get_level(0) == 0) {
            button_hold_time++;
            if (button_hold_time >= 30) { // Giữ 3 giây
                ESP_LOGE(TAG, "DA GIU NUT 3 GIAY -> DANG XOA WIFI...");
                nvs_flash_erase();
                nvs_flash_init();
                ESP_LOGW(TAG, "DA XOA XONG! KHOI DONG LAI...");
                esp_restart();
            }
        } else {
            button_hold_time = 0;
        }

        // ĐỌC CẢM BIẾN 
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (MPU6050_ADDR << 1) | I2C_MASTER_WRITE, true);
        i2c_master_write_byte(cmd, 0x3B, true);
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (MPU6050_ADDR << 1) | I2C_MASTER_READ, true);
        i2c_master_read(cmd, data, 6, I2C_MASTER_LAST_NACK);
        i2c_master_stop(cmd);
        
        esp_err_t ret = i2c_master_cmd_begin(I2C_MASTER_NUM, cmd, 1000 / portTICK_PERIOD_MS);
        i2c_cmd_link_delete(cmd);

        if (ret == ESP_OK) {
            r_ax = (data[0] << 8) | data[1];
            r_ay = (data[2] << 8) | data[3];
            r_az = (data[4] << 8) | data[5];

            double ax = r_ax / MPU6050_SCALE_FACTOR_2G;
            double ay = r_ay / MPU6050_SCALE_FACTOR_2G;
            double az = r_az / MPU6050_SCALE_FACTOR_2G;
            vector_sum = sqrt(pow(ax, 2) + pow(ay, 2) + pow(az, 2));

            if (vector_sum > FALL_THRESHOLD_G) {
                if (!is_fall_detected) {
                    ESP_LOGW(TAG, "!!! NGA !!!");
                    is_fall_detected = true;
                    if(mqtt_client) {
                        esp_mqtt_client_publish(mqtt_client, "canhbao/nga", "PHAT HIEN NGA!", 0, 1, 0);
                    }
                }
            } else {
                 if (is_fall_detected && vector_sum < 1.5) is_fall_detected = false;
            }
        }
        
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
}

//MAIN APP
void app_main(void)
{
    //Khởi tạo NVS (Bộ nhớ)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    //Khởi tạo MPU6050
    mpu6050_init();
    xTaskCreate(mpu_task, "mpu_task", 4096, NULL, 5, NULL);

    //Kiểm tra xem đã có Wifi chưa
    nvs_handle_t nvs;
    size_t len = sizeof(current_ssid);
    if (nvs_open("storage", NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_str(nvs, "ssid", current_ssid, &len);
        len = sizeof(current_pass);
        nvs_get_str(nvs, "pass", current_pass, &len);
        nvs_close(nvs);
    }

    if (strlen(current_ssid) > 0) {
        // --- ĐÃ CÓ WIFI ---
        ESP_LOGI(TAG, "Tim thay Wifi: %s. Dang ket noi...", current_ssid);
        wifi_init_sta(current_ssid, current_pass);
        start_webserver(false); // Chạy Web Server chế độ Giám sát
    } else {
        // --- CHƯA CÓ WIFI ---
        ESP_LOGI(TAG, "Chua co Wifi. Phat Wifi de cau hinh...");
        wifi_init_softap_config();
        start_webserver(true);  // Chạy Web Server chế độ Cấu hình
    }
}