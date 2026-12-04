#include "Display.hpp"
#include "Touch.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_websocket_client.h"
#include "esp_heap_caps.h"
#include "driver/usb_serial_jtag.h"
#include "lvgl.h"
#include "cJSON.h"

static const char* TAG = "WIFI";

#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

static EventGroupHandle_t wifi_event_group;

static constexpr int WIFI_CONNECTED_BIT = BIT0;

namespace {

constexpr int SCREEN_WIDTH = 480;
constexpr int SCREEN_HEIGHT = 320;
constexpr int LVGL_BUFFER_ROWS = 20;

Display* lvgl_display_driver = nullptr;
Touch* lvgl_touch_driver = nullptr;
uint16_t lvgl_draw_buffer[SCREEN_WIDTH * LVGL_BUFFER_ROWS];

struct NowPlayingUpdate {
    char title[96];
    char artist[96];
    char album[96];
    char previous_lyric[192];
    char current_lyric[192];
    char next_lyric[192];
    float position;
    float duration;
    bool playing;
    bool stress_test;
    uint32_t stress_cycle;
};

enum class BinaryImageType : uint8_t {
    none,
    artwork,
    metadata,
    lyrics,
};

struct BinaryImageUpdate {
    BinaryImageType type;
    uint8_t* pixels;
    uint16_t width;
    uint16_t height;
    size_t length;
};

struct NowPlayingWidgets {
    lv_obj_t* title;
    lv_obj_t* artist;
    lv_obj_t* album;
    lv_obj_t* previous_lyric;
    lv_obj_t* current_lyric;
    lv_obj_t* next_lyric;
    lv_obj_t* status;
    lv_obj_t* progress;
    lv_obj_t* position;
    lv_obj_t* duration;
    lv_obj_t* play_state;
    lv_obj_t* artwork_image;
    lv_obj_t* metadata_image;
    lv_obj_t* lyrics_image;
};

NowPlayingWidgets widgets = {};
QueueHandle_t now_playing_queue = nullptr;
QueueHandle_t artwork_queue = nullptr;
QueueHandle_t metadata_image_queue = nullptr;
QueueHandle_t lyrics_image_queue = nullptr;
lv_image_dsc_t artwork_image_descriptor = {};
lv_image_dsc_t metadata_image_descriptor = {};
lv_image_dsc_t lyrics_image_descriptor = {};
uint8_t* current_artwork_pixels = nullptr;
uint8_t* current_metadata_image_pixels = nullptr;
uint8_t* current_lyrics_image_pixels = nullptr;
bool usb_data_ready = false;

void lvgl_flush(
    lv_display_t* display,
    const lv_area_t* area,
    uint8_t* pixels
)
{
    const int width = area->x2 - area->x1 + 1;
    const int height = area->y2 - area->y1 + 1;

    lvgl_display_driver->drawRgb565(
        area->x1,
        area->y1,
        width,
        height,
        reinterpret_cast<const uint16_t*>(pixels)
    );

    lv_display_flush_ready(display);
}

lv_obj_t* make_label(
    lv_obj_t* parent,
    const char* text,
    int x,
    int y,
    uint32_t color
)
{
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

void control_button_event(lv_event_t* event)
{
    const char* action = static_cast<const char*>(
        lv_event_get_user_data(event)
    );
    ESP_LOGI("TOUCH", "Control pressed: %s", action);

    if (!usb_data_ready) {
        ESP_LOGW("TOUCH", "USB data driver is not ready");
        return;
    }

    char message[40];
    const int length = std::snprintf(
        message,
        sizeof(message),
        "CONTROL:%s\n",
        action
    );
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(message)) {
        ESP_LOGE("TOUCH", "Control message is too long");
        return;
    }

    const int written = usb_serial_jtag_write_bytes(
        message,
        length,
        pdMS_TO_TICKS(100)
    );
    if (written != length) {
        ESP_LOGW("TOUCH", "Could not send complete control message");
    }
}

lv_obj_t* make_control_button(
    lv_obj_t* parent,
    int x,
    int y,
    int width,
    int height,
    const char* action
)
{
    lv_obj_t* button = lv_button_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_color(
        button,
        lv_color_hex(0xFFFFFF),
        LV_STATE_PRESSED
    );
    lv_obj_set_style_bg_opa(button, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_scrollable(button, false);
    lv_obj_add_event_cb(
        button,
        control_button_event,
        LV_EVENT_CLICKED,
        const_cast<char*>(action)
    );
    return button;
}

void lvgl_touch_read(lv_indev_t*, lv_indev_data_t* data)
{
    static int16_t last_x = 0;
    static int16_t last_y = 0;

    int16_t x = 0;
    int16_t y = 0;
    if (lvgl_touch_driver->readScreen(x, y)) {
        last_x = x;
        last_y = y;
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->point.x = last_x;
        data->point.y = last_y;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

void create_static_now_playing_screen()
{
    lv_obj_t* screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101214), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(screen, 0, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);

    lv_obj_t* artwork = lv_obj_create(screen);
    lv_obj_set_pos(artwork, 12, 10);
    lv_obj_set_size(artwork, 84, 84);
    lv_obj_set_style_radius(artwork, 14, 0);
    lv_obj_set_style_bg_color(artwork, lv_color_hex(0xD7C59A), 0);
    lv_obj_set_style_border_width(artwork, 0, 0);
    lv_obj_set_style_pad_all(artwork, 0, 0);
    lv_obj_set_style_clip_corner(artwork, true, 0);
    make_label(artwork, "ALBUM\nART", 16, 25, 0x2B2B2B);
    widgets.artwork_image = lv_image_create(artwork);
    lv_obj_set_pos(widgets.artwork_image, 0, 0);
    lv_image_set_pivot(widgets.artwork_image, 0, 0);
    lv_image_set_scale(widgets.artwork_image, 192);
    lv_obj_set_hidden(widgets.artwork_image, true);

    widgets.title = make_label(screen, "Waiting for Music...", 112, 12, 0xFFFFFF);
    widgets.artist = make_label(screen, "Connect USB helper", 112, 38, 0xA4A8AD);
    widgets.album = make_label(screen, "-", 112, 61, 0x666B70);
    widgets.status = make_label(screen, "WAITING", 112, 82, 0x69D18A);
    lv_obj_set_style_text_font(widgets.title, &lv_font_montserrat_18, 0);
    lv_obj_set_width(widgets.title, 350);
    lv_obj_set_height(widgets.title, 22);
    lv_label_set_long_mode(widgets.title, LV_LABEL_LONG_MODE_DOTS);

    widgets.metadata_image = lv_image_create(screen);
    lv_obj_set_pos(widgets.metadata_image, 112, 10);
    lv_obj_set_style_image_recolor(
        widgets.metadata_image,
        lv_color_hex(0xFFFFFF),
        0
    );
    lv_obj_set_style_image_recolor_opa(widgets.metadata_image, LV_OPA_COVER, 0);
    lv_obj_set_hidden(widgets.metadata_image, true);

    lv_obj_t* divider = lv_obj_create(screen);
    lv_obj_set_pos(divider, 12, 104);
    lv_obj_set_size(divider, 448, 1);
    lv_obj_set_style_bg_color(divider, lv_color_hex(0x34383C), 0);
    lv_obj_set_style_border_width(divider, 0, 0);

    widgets.previous_lyric = make_label(
        screen, "", 24, 113, 0x777C82
    );
    widgets.current_lyric = make_label(
        screen, "Waiting for lyrics", 24, 151, 0xFFFFFF
    );
    widgets.next_lyric = make_label(
        screen, "", 24, 202, 0x777C82
    );

    lv_obj_set_width(widgets.previous_lyric, 432);
    lv_obj_set_width(widgets.current_lyric, 432);
    lv_obj_set_width(widgets.next_lyric, 432);
    lv_obj_set_height(widgets.previous_lyric, 32);
    lv_obj_set_height(widgets.current_lyric, 46);
    lv_obj_set_height(widgets.next_lyric, 32);
    lv_obj_set_style_text_font(widgets.current_lyric, &lv_font_montserrat_18, 0);
    lv_label_set_long_mode(widgets.previous_lyric, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_long_mode(widgets.current_lyric, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_long_mode(widgets.next_lyric, LV_LABEL_LONG_MODE_WRAP);

    widgets.lyrics_image = lv_image_create(screen);
    lv_obj_set_pos(widgets.lyrics_image, 24, 113);
    lv_obj_set_hidden(widgets.lyrics_image, true);

    widgets.progress = lv_bar_create(screen);
    lv_obj_set_pos(widgets.progress, 36, 239);
    lv_obj_set_size(widgets.progress, 408, 7);
    lv_bar_set_range(widgets.progress, 0, 100);
    lv_bar_set_value(widgets.progress, 68, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(widgets.progress, lv_color_hex(0x34383C), LV_PART_MAIN);
    lv_obj_set_style_bg_color(widgets.progress, lv_color_hex(0xF3F5F7), LV_PART_INDICATOR);
    lv_obj_set_style_radius(widgets.progress, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(widgets.progress, 4, LV_PART_INDICATOR);

    widgets.position = make_label(screen, "02:04", 36, 252, 0x8A8F94);
    widgets.duration = make_label(screen, "03:01", 401, 252, 0x8A8F94);
    make_label(screen, "<<", 116, 284, 0xFFFFFF);
    widgets.play_state = make_label(screen, "PAUSE", 209, 284, 0xFFFFFF);
    make_label(screen, ">>", 351, 284, 0xFFFFFF);

    make_control_button(screen, 80, 270, 105, 50, "previous");
    make_control_button(screen, 185, 270, 120, 50, "play_pause");
    make_control_button(screen, 305, 270, 105, 50, "next");
}

void format_time(float seconds, char* output, size_t output_size)
{
    const int total_seconds = seconds > 0 ? static_cast<int>(seconds) : 0;
    std::snprintf(
        output,
        output_size,
        "%02d:%02d",
        total_seconds / 60,
        total_seconds % 60
    );
}

void update_now_playing_screen(const NowPlayingUpdate& update)
{
    lv_label_set_text(widgets.title, update.title);
    lv_label_set_text(widgets.artist, update.artist);
    lv_label_set_text(widgets.album, update.album);
    lv_label_set_text(widgets.previous_lyric, update.previous_lyric);
    lv_label_set_text(widgets.current_lyric, update.current_lyric);
    lv_label_set_text(widgets.next_lyric, update.next_lyric);
    lv_label_set_text(widgets.status, update.playing ? "NOW PLAYING" : "PAUSED");
    lv_label_set_text(widgets.play_state, update.playing ? "PAUSE" : "PLAY");

    const int progress = update.duration > 0
        ? static_cast<int>((update.position / update.duration) * 100.0f)
        : 0;
    lv_bar_set_value(widgets.progress, progress, LV_ANIM_OFF);

    char position[16];
    char duration[16];
    format_time(update.position, position, sizeof(position));
    format_time(update.duration, duration, sizeof(duration));
    lv_label_set_text(widgets.position, position);
    lv_label_set_text(widgets.duration, duration);
}

void update_image(
    const BinaryImageUpdate& update,
    lv_image_dsc_t& descriptor,
    uint8_t*& current_pixels,
    lv_obj_t* image_widget
)
{
    uint8_t* previous_pixels = current_pixels;
    current_pixels = update.pixels;

    descriptor = {};
    descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    const bool is_a8 = update.type == BinaryImageType::metadata;
    descriptor.header.cf = is_a8
        ? LV_COLOR_FORMAT_A8
        : LV_COLOR_FORMAT_RGB565;
    descriptor.header.w = update.width;
    descriptor.header.h = update.height;
    descriptor.header.stride = is_a8 ? update.width : update.width * 2;
    descriptor.data_size = update.length;
    descriptor.data = current_pixels;

    lv_image_set_src(image_widget, &descriptor);
    lv_obj_set_hidden(image_widget, false);
    lv_obj_invalidate(image_widget);

    if (previous_pixels != nullptr) {
        heap_caps_free(previous_pixels);
    }
}

void update_artwork(const BinaryImageUpdate& update)
{
    update_image(
        update,
        artwork_image_descriptor,
        current_artwork_pixels,
        widgets.artwork_image
    );
}

void update_metadata_image(const BinaryImageUpdate& update)
{
    update_image(
        update,
        metadata_image_descriptor,
        current_metadata_image_pixels,
        widgets.metadata_image
    );

    lv_obj_set_hidden(widgets.title, true);
    lv_obj_set_hidden(widgets.artist, true);
    lv_obj_set_hidden(widgets.album, true);
}

void update_lyrics_image(const BinaryImageUpdate& update)
{
    update_image(
        update,
        lyrics_image_descriptor,
        current_lyrics_image_pixels,
        widgets.lyrics_image
    );

    lv_obj_set_hidden(widgets.previous_lyric, true);
    lv_obj_set_hidden(widgets.current_lyric, true);
    lv_obj_set_hidden(widgets.next_lyric, true);
}

void init_lvgl(Display& display, Touch& touch)
{
    lv_init();
    lvgl_display_driver = &display;
    lvgl_touch_driver = &touch;

    lv_display_t* lv_display = lv_display_create(SCREEN_WIDTH, SCREEN_HEIGHT);
    lv_display_set_color_format(lv_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(lv_display, lvgl_flush);
    lv_display_set_buffers(
        lv_display,
        lvgl_draw_buffer,
        nullptr,
        sizeof(lvgl_draw_buffer),
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );

    create_static_now_playing_screen();

    lv_indev_t* touch_indev = lv_indev_create();
    lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch_indev, lvgl_touch_read);
}

} // namespace

/*
static void wifi_event_handler(
    void* arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void* event_data
)
{
    // The Wi-Fi driver has started.
    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_START) {

        ESP_LOGI(TAG, "Wi-Fi started, connecting...");

        esp_wifi_connect();
    }

    // The Wi-Fi connection was lost.
    else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {

        auto* event = static_cast<wifi_event_sta_disconnected_t*>(event_data);

        ESP_LOGW(
            TAG,
            "Disconnected. reason = %d",
            event->reason
        );


        esp_wifi_connect();
    }

    // The router assigned an IP address.
    else if (event_base == IP_EVENT &&
             event_id == IP_EVENT_STA_GOT_IP) {

        auto* event =
            static_cast<ip_event_got_ip_t*>(event_data);

        ESP_LOGI(
            TAG,
            "Got IP: " IPSTR,
            IP2STR(&event->ip_info.ip)
        );

        xEventGroupSetBits(
            wifi_event_group,
            WIFI_CONNECTED_BIT
        );
    }
}


static void wifi_init()
{
    // The ESP32 Wi-Fi driver uses NVS.
    ESP_ERROR_CHECK(
        nvs_flash_init()
    );

    // Initialize the TCP/IP network stack.
    ESP_ERROR_CHECK(
        esp_netif_init()
    );

    // Create the ESP-IDF event loop.
    ESP_ERROR_CHECK(
        esp_event_loop_create_default()
    );

    // Create the Wi-Fi station network interface.
    esp_netif_create_default_wifi_sta();

    // Use the default Wi-Fi driver configuration.
    wifi_init_config_t cfg =
        WIFI_INIT_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(
        esp_wifi_init(&cfg)
    );

    wifi_event_group =
        xEventGroupCreate();

    // Register the Wi-Fi event handler.
    ESP_ERROR_CHECK(
        esp_event_handler_register(
            WIFI_EVENT,
            ESP_EVENT_ANY_ID,
            wifi_event_handler,
            nullptr
        )
    );

    // Register the IP address event handler.
    ESP_ERROR_CHECK(
        esp_event_handler_register(
            IP_EVENT,
            IP_EVENT_STA_GOT_IP,
            wifi_event_handler,
            nullptr
        )
    );

    // Configure the SSID and password.
    wifi_config_t wifi_config = {};

    std::strncpy(
        reinterpret_cast<char*>(wifi_config.sta.ssid),
        WIFI_SSID,
        sizeof(wifi_config.sta.ssid)
    );

    std::strncpy(
        reinterpret_cast<char*>(wifi_config.sta.password),
        WIFI_PASSWORD,
        sizeof(wifi_config.sta.password)
    );

    // Run the ESP32 as a station.
    ESP_ERROR_CHECK(
        esp_wifi_set_mode(WIFI_MODE_STA)
    );

    ESP_ERROR_CHECK(
        esp_wifi_set_config(
            WIFI_IF_STA,
            &wifi_config
        )
    );

    // Start the Wi-Fi driver.
    ESP_ERROR_CHECK(
        esp_wifi_start()
    );

    ESP_LOGI(TAG, "Waiting for Wi-Fi...");

    // Wait until the station receives an IP address.
    xEventGroupWaitBits(
        wifi_event_group,
        WIFI_CONNECTED_BIT,
        pdFALSE,
        pdTRUE,
        portMAX_DELAY
    );

    ESP_LOGI(TAG, "Connected!");
}

static void websocket_event_handler(
    void* handler_args,
    esp_event_base_t base,
    int32_t event_id,
    void* event_data
)
{
    auto* data =
        static_cast<esp_websocket_event_data_t*>(event_data);

    switch (event_id) {

        case WEBSOCKET_EVENT_CONNECTED:
            ESP_LOGI("WS", "Connected to Mac");
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            ESP_LOGW("WS", "Disconnected");
            break;

        case WEBSOCKET_EVENT_DATA:
            ESP_LOGI(
                "WS",
                "Received: %.*s",
                data->data_len,
                data->data_ptr
            );
            break;

        case WEBSOCKET_EVENT_ERROR:
            ESP_LOGE("WS", "WebSocket error");
            break;

        default:
            break;
    }
}

static esp_websocket_client_handle_t websocket_init()
{
    esp_websocket_client_config_t config = {};

    config.uri =
        "ws://100.101.26.143:8000/ws";

    esp_websocket_client_handle_t client =
        esp_websocket_client_init(&config);

    ESP_ERROR_CHECK(
        esp_websocket_register_events(
            client,
            WEBSOCKET_EVENT_ANY,
            websocket_event_handler,
            nullptr
        )
    );

    ESP_ERROR_CHECK(
        esp_websocket_client_start(client)
    );

    return client;
}
*/

static void usb_data_init()
{
    usb_serial_jtag_driver_config_t config = {
        .tx_buffer_size = 1024,
        .rx_buffer_size = 1024,
    };

    ESP_ERROR_CHECK(
        usb_serial_jtag_driver_install(&config)
    );
    usb_data_ready = true;
}

static void copy_json_string(
    cJSON* root,
    const char* key,
    char* destination,
    size_t destination_size,
    const char* fallback
)
{
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
    const char* text = cJSON_IsString(value) ? value->valuestring : fallback;
    std::snprintf(destination, destination_size, "%s", text);
}

static bool parse_binary_image_header(
    const std::string& message,
    BinaryImageUpdate& image
)
{
    cJSON* root = cJSON_Parse(message.c_str());
    if (root == nullptr) {
        return false;
    }

    const cJSON* type = cJSON_GetObjectItemCaseSensitive(root, "type");
    const cJSON* width = cJSON_GetObjectItemCaseSensitive(root, "width");
    const cJSON* height = cJSON_GetObjectItemCaseSensitive(root, "height");
    const cJSON* length = cJSON_GetObjectItemCaseSensitive(root, "length");

    const bool valid_numbers = cJSON_IsNumber(width)
        && cJSON_IsNumber(height)
        && cJSON_IsNumber(length);

    if (!cJSON_IsString(type) || !valid_numbers) {
        cJSON_Delete(root);
        return false;
    }

    if (std::strcmp(type->valuestring, "artwork") == 0) {
        image.type = BinaryImageType::artwork;
    } else if (std::strcmp(type->valuestring, "metadata_image") == 0) {
        image.type = BinaryImageType::metadata;
    } else if (std::strcmp(type->valuestring, "lyrics_image") == 0) {
        image.type = BinaryImageType::lyrics;
    } else {
        cJSON_Delete(root);
        return false;
    }

    image.width = static_cast<uint16_t>(width->valueint);
    image.height = static_cast<uint16_t>(height->valueint);
    image.length = static_cast<size_t>(length->valuedouble);
    image.pixels = nullptr;

    const bool valid_artwork = image.type == BinaryImageType::artwork
        && image.width == 112
        && image.height == 112;
    const bool valid_metadata = image.type == BinaryImageType::metadata
        && image.width == 350
        && image.height == 66;
    const bool valid_lyrics = image.type == BinaryImageType::lyrics
        && image.width == 432
        && image.height == 112;
    const size_t expected_length = valid_metadata
        ? static_cast<size_t>(image.width) * image.height
        : static_cast<size_t>(image.width) * image.height * 2;
    const bool valid_size = (valid_artwork || valid_metadata || valid_lyrics)
        && image.length == expected_length;

    cJSON_Delete(root);
    return valid_size;
}

static bool parse_now_playing_message(
    const std::string& message,
    NowPlayingUpdate& update
)
{
    cJSON* root = cJSON_Parse(message.c_str());
    if (root == nullptr) {
        return false;
    }

    const cJSON* type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type)) {
        cJSON_Delete(root);
        return false;
    }

    if (std::strcmp(type->valuestring, "test") == 0) {
        copy_json_string(root, "message", update.title, sizeof(update.title), "USB test");
        std::snprintf(update.artist, sizeof(update.artist), "%s", "USB connected");
        std::snprintf(update.album, sizeof(update.album), "%s", "Test message");
        std::snprintf(update.previous_lyric, sizeof(update.previous_lyric), "%s", "");
        std::snprintf(update.current_lyric, sizeof(update.current_lyric), "%s", "USB test passed");
        std::snprintf(update.next_lyric, sizeof(update.next_lyric), "%s", "");
        update.position = 0;
        update.duration = 0;
        update.playing = false;
        update.stress_test = false;
        update.stress_cycle = 0;
        cJSON_Delete(root);
        return true;
    }

    const bool is_now_playing = std::strcmp(
        type->valuestring,
        "now_playing"
    ) == 0;
    const bool is_stress_test = std::strcmp(
        type->valuestring,
        "stress_test"
    ) == 0;
    if (!is_now_playing && !is_stress_test) {
        cJSON_Delete(root);
        return false;
    }

    copy_json_string(root, "title", update.title, sizeof(update.title), "Not playing");
    copy_json_string(root, "artist", update.artist, sizeof(update.artist), "-");
    copy_json_string(root, "album", update.album, sizeof(update.album), "-");
    copy_json_string(
        root,
        "previous_lyric",
        update.previous_lyric,
        sizeof(update.previous_lyric),
        ""
    );
    copy_json_string(
        root,
        "current_lyric",
        update.current_lyric,
        sizeof(update.current_lyric),
        "No synced lyrics"
    );
    copy_json_string(
        root,
        "next_lyric",
        update.next_lyric,
        sizeof(update.next_lyric),
        ""
    );

    const cJSON* position = cJSON_GetObjectItemCaseSensitive(root, "position");
    const cJSON* duration = cJSON_GetObjectItemCaseSensitive(root, "duration");
    const cJSON* playing = cJSON_GetObjectItemCaseSensitive(root, "playing");
    update.position = cJSON_IsNumber(position)
        ? static_cast<float>(position->valuedouble)
        : 0.0f;
    update.duration = cJSON_IsNumber(duration)
        ? static_cast<float>(duration->valuedouble)
        : 0.0f;
    update.playing = cJSON_IsTrue(playing);
    const cJSON* cycle = cJSON_GetObjectItemCaseSensitive(root, "cycle");
    update.stress_test = is_stress_test;
    update.stress_cycle = cJSON_IsNumber(cycle)
        ? static_cast<uint32_t>(cycle->valuedouble)
        : 0;

    cJSON_Delete(root);
    return true;
}

static void usb_receive_task(void* arg)
{
    uint8_t buffer[128];
    std::string message;
    uint8_t* image_buffer = nullptr;
    BinaryImageType image_type = BinaryImageType::none;
    size_t image_expected = 0;
    size_t image_received = 0;
    uint16_t image_width = 0;
    uint16_t image_height = 0;

    while (true) {
        int len = usb_serial_jtag_read_bytes(
            buffer,
            sizeof(buffer),
            pdMS_TO_TICKS(100)
        );

        for (int i = 0; i < len; ++i) {
            if (image_buffer != nullptr) {
                image_buffer[image_received++] = buffer[i];

                if (image_received == image_expected) {
                    BinaryImageUpdate image = {
                        .type = image_type,
                        .pixels = image_buffer,
                        .width = image_width,
                        .height = image_height,
                        .length = image_expected,
                    };

                    QueueHandle_t target_queue = lyrics_image_queue;
                    if (image.type == BinaryImageType::artwork) {
                        target_queue = artwork_queue;
                    } else if (image.type == BinaryImageType::metadata) {
                        target_queue = metadata_image_queue;
                    }
                    BinaryImageUpdate stale_image;
                    if (xQueueReceive(target_queue, &stale_image, 0) == pdTRUE) {
                        heap_caps_free(stale_image.pixels);
                    }
                    xQueueOverwrite(target_queue, &image);

                    image_buffer = nullptr;
                    image_type = BinaryImageType::none;
                    image_expected = 0;
                    image_received = 0;

                    const char ack[] = "ACK\n";
                    usb_serial_jtag_write_bytes(
                        ack,
                        sizeof(ack) - 1,
                        pdMS_TO_TICKS(100)
                    );
                }

                continue;
            }

            char c = static_cast<char>(buffer[i]);

            if (c == '\n') {
                if (message.empty()) {
                    continue;
                }

                BinaryImageUpdate image = {};
                if (parse_binary_image_header(message, image)) {
                    image_buffer = static_cast<uint8_t*>(heap_caps_malloc(
                        image.length,
                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
                    ));

                    if (image_buffer != nullptr) {
                        image_type = image.type;
                        image_expected = image.length;
                        image_received = 0;
                        image_width = image.width;
                        image_height = image.height;

                        const char ready[] = "READY\n";
                        usb_serial_jtag_write_bytes(
                            ready,
                            sizeof(ready) - 1,
                            pdMS_TO_TICKS(100)
                        );
                    } else {
                        ESP_LOGE(
                            "USB_DATA",
                            "Could not allocate %u bytes for image",
                            static_cast<unsigned>(image.length)
                        );
                        const char nack[] = "NACK\n";
                        usb_serial_jtag_write_bytes(
                            nack,
                            sizeof(nack) - 1,
                            pdMS_TO_TICKS(100)
                        );
                    }

                    message.clear();
                    continue;
                }

                NowPlayingUpdate update = {};
                const bool parsed = parse_now_playing_message(message, update);

                if (parsed) {
                    xQueueOverwrite(now_playing_queue, &update);
                    if (update.stress_test) {
                        ESP_LOGI(
                            "STRESS",
                            "cycle=%u internal_free=%u internal_min=%u "
                            "psram_free=%u psram_min=%u",
                            static_cast<unsigned>(update.stress_cycle),
                            static_cast<unsigned>(heap_caps_get_free_size(
                                MALLOC_CAP_INTERNAL
                            )),
                            static_cast<unsigned>(heap_caps_get_minimum_free_size(
                                MALLOC_CAP_INTERNAL
                            )),
                            static_cast<unsigned>(heap_caps_get_free_size(
                                MALLOC_CAP_SPIRAM
                            )),
                            static_cast<unsigned>(heap_caps_get_minimum_free_size(
                                MALLOC_CAP_SPIRAM
                            ))
                        );
                    } else {
                        ESP_LOGI("USB_DATA", "Now playing: %s", update.title);
                    }
                } else {
                    ESP_LOGW(
                        "USB_DATA",
                        "Invalid JSON (%u bytes): %s",
                        static_cast<unsigned>(message.size()),
                        message.c_str()
                    );
                }

                const char* response = parsed ? "ACK\n" : "NACK\n";
                usb_serial_jtag_write_bytes(
                    response,
                    std::strlen(response),
                    pdMS_TO_TICKS(100)
                );

                message.clear();
            } else if (c != '\r') {
                // USB monitor may leave control bytes in the RX buffer.
                // A protocol message always starts with a JSON object.
                if (message.empty() && c != '{') {
                    continue;
                }

                if (message.size() < 2048) {
                    message += c;
                } else {
                    message.clear();
                    ESP_LOGW("USB_DATA", "Message exceeded 2048 bytes");
                }
            }
        }
    }
}

extern "C" void app_main()
{
    ESP_LOGI(
        "MEMORY",
        "Available PSRAM: %u bytes",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM))
    );

    Display display;
    Touch touch;

    display.init();
    touch.init();
    init_lvgl(display, touch);

    usb_data_init();
    now_playing_queue = xQueueCreate(1, sizeof(NowPlayingUpdate));
    ESP_ERROR_CHECK(now_playing_queue != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    artwork_queue = xQueueCreate(1, sizeof(BinaryImageUpdate));
    ESP_ERROR_CHECK(artwork_queue != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    metadata_image_queue = xQueueCreate(1, sizeof(BinaryImageUpdate));
    ESP_ERROR_CHECK(metadata_image_queue != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    lyrics_image_queue = xQueueCreate(1, sizeof(BinaryImageUpdate));
    ESP_ERROR_CHECK(lyrics_image_queue != nullptr ? ESP_OK : ESP_ERR_NO_MEM);

    xTaskCreate(
        usb_receive_task,
        "usb_receive_task",
        6144,
        nullptr,
        5,
        nullptr
    );

    while (true) {
        NowPlayingUpdate update;
        if (xQueueReceive(now_playing_queue, &update, 0) == pdTRUE) {
            update_now_playing_screen(update);
        }

        BinaryImageUpdate artwork;
        if (xQueueReceive(artwork_queue, &artwork, 0) == pdTRUE) {
            update_artwork(artwork);
        }

        BinaryImageUpdate metadata_image;
        if (xQueueReceive(metadata_image_queue, &metadata_image, 0) == pdTRUE) {
            update_metadata_image(metadata_image);
        }

        BinaryImageUpdate lyrics_image;
        if (xQueueReceive(lyrics_image_queue, &lyrics_image, 0) == pdTRUE) {
            update_lyrics_image(lyrics_image);
        }

        lv_tick_inc(10);
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
