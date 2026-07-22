#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include "llcc68_driver.h"
#include <zephyr/shell/shell.h>
#include <zephyr/version.h>
#include <ctype.h>
#include <stdlib.h>
#include <zephyr/drivers/uart.h>
#include "radio_driver.h"
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/drivers/i2c.h>
#include <math.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_DBG);

#define SERVER_IP   "34.133.23.147"
#define SERVER_PORT 5003
#define HTTP_PATH   "/insert-realtime-data"
#define DEV_ID "D7"

#define EC200_UART_NODE DT_NODELABEL(uart0)
#define APN "iot.airtel.in"
#define MPU6050_ADDR           0x68
#define MPU6050_ACCEL_XOUT_H   0x3B
//LOG_MODULE_REGISTER(main, LOG_LEVEL_DBG);

/* Devices */
static const struct device *ec200_uart;
static const struct device *i2c_dev;

static float pitch = 0.0f;
static float roll = 0.0f;
static int vibration = 0;

static float prev_ax = 0.0f;
static float prev_ay = 0.0f;
static float prev_az = 0.0f;

/* RX buffer */
static char rx_buf[256];
static int rx_idx = 0;

/* Status */
static int g_csq = 99;
static bool g_registered = false;

/* ---------------- GNSS VARIABLES ---------------- */
static char latitude[32] = "0";
static char longitude[32] = "0";
static char altitude[32] = "0";
static char speed[32] = "0";

/* -------------------------------------------------------------------------- */
static void usb_init(void)
{
    int ret = usb_enable(NULL);
    if (ret != 0) {
        printk("USB init failed: %d\r\n", ret);
        return;
    }

    k_sleep(K_SECONDS(2));

    printk("\r\nUSB CDC ACM READY\r\n");
}
/* -------------------------------------------------------------------------- */

/* Parse modem responses */
static void parse_modem_line(const char *line)
{
    int value, n;

    if (sscanf(line, "+CSQ: %d,%d", &value, &n) == 2) {
        g_csq = value;
    }

    if (sscanf(line, "+CREG: %d,%d", &n, &value) == 2) {
        g_registered = (value == 1 || value == 5);
    }

    if (sscanf(line, "+CGREG: %d,%d", &n, &value) == 2) {
        if (value == 1 || value == 5) g_registered = true;
    }

    /* ---------------- GNSS PARSE ---------------- */
    if (strstr(line, "+QGPSLOC:") != NULL) {

        char tmp[128];
        strncpy(tmp, line, sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = '\0';

        char *token = strtok(tmp, ":, ");
        int field = 0;

        while (token != NULL) {
            token = strtok(NULL, ", ");
            if (!token) break;

            field++;

            switch (field) {
                case 2: strncpy(latitude, token, sizeof(latitude)); break;
                case 3: strncpy(longitude, token, sizeof(longitude)); break;
                case 5: strncpy(altitude, token, sizeof(altitude)); break;
                case 8: strncpy(speed, token, sizeof(speed)); break;
                default: break;
            }
        }

        printk("[GNSS] Lat=%s Lon=%s Alt=%s Speed=%s\r\n",
               latitude, longitude, altitude, speed);
    }
}

/* UART RX */
static void ec200_rx_cb(const struct device *dev, void *user_data)
{
    uint8_t c;

    while (uart_fifo_read(ec200_uart, &c, 1) > 0) {

        printk("%c", c);

        if (rx_idx < sizeof(rx_buf) - 1) {
            rx_buf[rx_idx++] = c;
        }

        if (c == '\n') {
            rx_buf[rx_idx] = '\0';
            parse_modem_line(rx_buf);
            rx_idx = 0;
            memset(rx_buf, 0, sizeof(rx_buf));
        }
    }
}

/* UART init */
static void ec200_uart_init_irq(void)
{
    uart_irq_callback_user_data_set(ec200_uart, ec200_rx_cb, NULL);
    uart_irq_rx_enable(ec200_uart);
}

/* Send AT */
static void ec_cmd(const char *cmd, int delay_ms)
{
    printk("\r\nTX: %s\r\n", cmd);

    for (int i = 0; i < strlen(cmd); i++) {
        uart_poll_out(ec200_uart, cmd[i]);
    }

    uart_poll_out(ec200_uart, '\r');
    uart_poll_out(ec200_uart, '\n');

    k_msleep(delay_ms);
}

/* Check network */
static bool check_cellular_available(void)
{
    g_csq = 99;
    g_registered = false;

    ec_cmd("AT+CSQ", 2000);
    ec_cmd("AT+CREG?", 2000);
    ec_cmd("AT+CGREG?", 2000);

    return (g_registered && g_csq >= 10 && g_csq != 99);
}

/* ---------------- GNSS FUNCTION ---------------- */
static void get_gnss_from_ec200(void)
{
    printk("\r\n[GNSS] Fetching...\r\n");

    ec_cmd("AT+QGPS=1", 2000);
    k_sleep(K_SECONDS(2));
    ec_cmd("AT+QGPSLOC=2", 3000);
}

/* ---------------- LORA FALLBACK ---------------- */
//static void lora_send_counter(int counter)
//{
  //  char msg[128];
	
    //snprintf(msg, sizeof(msg),
      //       "CNT:%d,LAT:%s,LON:%s,ALT:%s,SPD:%s",
        //     counter, latitude, longitude, altitude, speed);
	//sendData(msg);
    //printk("\r\n[LORA] %s\r\n", msg);
//}

static void lora_send_counter(void)
{
    char msg[256];

    snprintf(msg, sizeof(msg),
             "DEV:%s,LAT:%s,LON:%s,ALT:%s,SPD:%s,PIT:%.2f,ROL:%.2f,VIB:%f",
             DEV_ID,
             latitude,
             longitude,
             altitude,
             speed,
             pitch,
             roll,
             vibration);

    sendData(msg);

    printk("\r\n[LORA] %s\r\n", msg);
}

/* ---------------- HTTP SEND ---------------- */
static void send_counter_to_server(void)
{
    char cmd[256];
    char body[256];
    char req[512];

    snprintf(body, sizeof(body),
         "{"
         "\"device_id\":\"%s\","
         "\"latitude\":\"%s\","
         "\"longitude\":\"%s\","
         "\"altitude\":\"%s\","
         "\"speed\":\"%s\","
         "\"pitch\":%.2f,"
         "\"roll\":%.2f,"
         "\"vibration\":%f"
         "}",
         DEV_ID,
         latitude,
         longitude,
         altitude,
         speed,
         pitch,
         roll,
         vibration);

    snprintf(cmd, sizeof(cmd),
             "AT+QIOPEN=1,0,\"TCP\",\"%s\",%d,0,1",
             SERVER_IP, SERVER_PORT);

    ec_cmd(cmd, 4000);

    int len = snprintf(req, sizeof(req),
        "POST %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s",
        HTTP_PATH,
        SERVER_IP, SERVER_PORT,
        strlen(body),
        body);

    snprintf(cmd, sizeof(cmd), "AT+QISEND=0,%d", len);
    ec_cmd(cmd, 2000);

    for (int i = 0; i < len; i++) {
        uart_poll_out(ec200_uart, req[i]);
    }

    uart_poll_out(ec200_uart, 0x1A);

    k_msleep(5000);

    ec_cmd("AT+QICLOSE=0", 1000);
}

static void read_pitch_roll_vibration(void)
{
    uint8_t reg = MPU6050_ACCEL_XOUT_H;
    uint8_t data[6];

    if (i2c_write_read(i2c_dev,
                       MPU6050_ADDR,
                       &reg,
                       1,
                       data,
                       6))
    {
        printk("MPU6050 read failed\r\n");
        return;
    }

    int16_t ax = (int16_t)((data[0] << 8) | data[1]);
    int16_t ay = (int16_t)((data[2] << 8) | data[3]);
    int16_t az = (int16_t)((data[4] << 8) | data[5]);

    float ax_g = ax / 16384.0f;
    float ay_g = ay / 16384.0f;
    float az_g = az / 16384.0f;

    pitch = atan2f(ax_g,
                   sqrtf((ay_g * ay_g) + (az_g * az_g)))
            * 57.2958f;

    roll = atan2f(ay_g,
                  sqrtf((ax_g * ax_g) + (az_g * az_g)))
           * 57.2958f;

    float vib =
        fabsf(ax_g - prev_ax) +
        fabsf(ay_g - prev_ay) +
        fabsf(az_g - prev_az);

    vibration = vib;

    prev_ax = ax_g;
    prev_ay = ay_g;
    prev_az = az_g;

    printk("Pitch=%.2f Roll=%.2f Vib=%f\r\n",
           pitch,
           roll,
           vibration);
}

/* ---------------- MAIN ---------------- */
int main(void)
{
    int counter = 1;

    usb_init();

    ec200_uart = DEVICE_DT_GET(EC200_UART_NODE);
    i2c_dev = DEVICE_DT_GET(DT_NODELABEL(i2c0));

    if (!device_is_ready(ec200_uart)) {
        printk("UART not ready\r\n");
        return 0;
    }

    ec200_uart_init_irq();

    k_sleep(K_SECONDS(5));

    ConfigureLora();

    ec_cmd("AT", 2000);
    ec_cmd("ATE0", 2000);
    ec_cmd("AT+CPIN?", 3000);

    ec_cmd("AT+QICSGP=1,1,\"airtelgprs.com\",\"\",\"\",1", 3000);
    ec_cmd("AT+QIACT=1", 5000);

    printk("\r\nSYSTEM STARTED\r\n");

    while (1) {

        /* GNSS FETCH ADDED */
        get_gnss_from_ec200();
        i2c_dev = DEVICE_DT_GET(DT_NODELABEL(i2c0));

if (!device_is_ready(i2c_dev))
{
    printk("I2C0 not ready\r\n");
    return 0;
}

uint8_t wake_cmd[2] = {0x6B, 0x00};

i2c_write(i2c_dev, wake_cmd, 2, MPU6050_ADDR);

        read_pitch_roll_vibration(); 

        if (check_cellular_available()) {
            send_counter_to_server();
        } else {
            lora_send_counter();
        }

        counter++;

        k_sleep(K_SECONDS(60));
    }
}