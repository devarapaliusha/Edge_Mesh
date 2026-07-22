#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/sys/printk.h>
#include <zephyr/logging/log.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

#include "llcc68_driver.h"
#include "radio_driver.h"

/* -------------------------------------------------------------------------- */
/* SERVER CONFIG                                                               */
/* -------------------------------------------------------------------------- */

#define SERVER_IP      "34.133.23.147"
#define SERVER_PORT    5003
#define HTTP_PATH      "/insert-realtime-data"

#define EC200_UART_NODE DT_NODELABEL(uart0)
#define APN "iot.airtel.in"
LOG_MODULE_REGISTER(main, LOG_LEVEL_DBG);

/* -------------------------------------------------------------------------- */
/* GLOBALS                                                                     */
/* -------------------------------------------------------------------------- */

static const struct device *ec200_uart;

static char ec_rx_buf[2048];
static int ec_rx_idx = 0;

/* Parsed values */
static char dev_id[7] = {0};

static float latitude = 0.0;
static float longitude = 0.0;
static float altitude = 0.0;
static float speed = 0.0;

static float pitch = 0.0;
static float roll = 0.0;
static float vibration = 0.0;


/* -------------------------------------------------------------------------- */
/* USB INIT                                                                    */
/* -------------------------------------------------------------------------- */

static void usb_init(void)
{
    int ret;

    ret = usb_enable(NULL);

    if (ret != 0) {
        printk("USB INIT FAILED: %d\r\n", ret);
        return;
    }

    k_sleep(K_SECONDS(3));

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" USB CDC ACM READY\r\n");
    printk("==================================================\r\n");
}

/* -------------------------------------------------------------------------- */
/* UART RX CALLBACK                                                            */
/* -------------------------------------------------------------------------- */

static void ec200_rx_cb(const struct device *dev, void *user_data)
{
    uint8_t c;

    ARG_UNUSED(dev);
    ARG_UNUSED(user_data);

    while (uart_fifo_read(ec200_uart, &c, 1) > 0) {

        printk("%c", c);

        if (ec_rx_idx < sizeof(ec_rx_buf) - 1) {
            ec_rx_buf[ec_rx_idx++] = c;
            ec_rx_buf[ec_rx_idx] = '\0';
        }
    }
}

/* -------------------------------------------------------------------------- */
/* UART IRQ INIT                                                               */
/* -------------------------------------------------------------------------- */

static void ec200_uart_init_irq(void)
{
    uart_irq_callback_user_data_set(ec200_uart,
                                    ec200_rx_cb,
                                    NULL);

    uart_irq_rx_enable(ec200_uart);

    printk("EC200 UART IRQ ENABLED\r\n");
}

/* -------------------------------------------------------------------------- */
/* SEND AT COMMAND                                                             */
/* -------------------------------------------------------------------------- */

static void ec_cmd(const char *cmd, int delay_ms)
{
    memset(ec_rx_buf, 0, sizeof(ec_rx_buf));
    ec_rx_idx = 0;

    printk("\r\n==================================================\r\n");
    printk("[TX]: %s\r\n", cmd);
    printk("--------------------------------------------------\r\n");

    for (int i = 0; i < strlen(cmd); i++) {
        uart_poll_out(ec200_uart, cmd[i]);
    }

    uart_poll_out(ec200_uart, '\r');
    uart_poll_out(ec200_uart, '\n');

    k_msleep(delay_ms);
}

/* -------------------------------------------------------------------------- */
/* EC200 INIT                                                                  */
/* -------------------------------------------------------------------------- */

static void ec200_init(void)
{
    char apn_cmd[128];

    usb_init();

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" EC200 INITIALIZATION\r\n");
    printk("==================================================\r\n");

    ec200_uart = DEVICE_DT_GET(EC200_UART_NODE);

    if (!device_is_ready(ec200_uart)) {

        printk("UART0 DEVICE NOT READY\r\n");
        return;
    }

    printk("UART0 DEVICE READY\r\n");

    ec200_uart_init_irq();

    k_sleep(K_SECONDS(5));

    ec_cmd("AT", 3000);

    ec_cmd("ATE0", 3000);

    ec_cmd("ATI", 5000);

    ec_cmd("AT+CPIN?", 3000);

    snprintf(apn_cmd,
             sizeof(apn_cmd),
             "AT+QICSGP=1,1,\"%s\",\"\",\"\",1",
             APN);

    ec_cmd(apn_cmd, 3000);

    ec_cmd("AT+QIACT=1", 8000);

    ec_cmd("AT+QIACT?", 5000);

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" EC200 READY\r\n");
    printk("==================================================\r\n");
}

/* -------------------------------------------------------------------------- */
/* PARSE LORA STRING                                                           */
/* -------------------------------------------------------------------------- */

static bool parse_lora_data(char *rx_msg)
{
    /*
     * Example input:
     * CNT:6,LAT:20.400000,LON:81.060000,ALT:300,SPD:10
     */

    int ret;

    ret = sscanf(rx_msg,
             "DEV:%6[^,],LAT:%f,LON:%f,ALT:%f,SPD:%f,PIT:%f,ROL:%f,VIB:%f",
             dev_id,
             &latitude,
             &longitude,
             &altitude,
             &speed,
             &pitch,
             &roll,
             &vibration);
    if (ret != 8) {

        printk("\r\n");
        printk("wating TO PARSE LORA DATA\r\n");

        return false;
    }

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" PARSED VALUES\r\n");
    printk("==================================================\r\n");

    printk("LATITUDE PRINT\r\n");
    printk("LONGITUDE PRINT\r\n");
    printk("ALTITUDE PRINT\r\n");
    printk("SPEED PRINT\r\n");
    printk("PITCH PRINT\r\n");
    printk("ROLL PRINT\r\n");
    printk("VIBRATION PRINT\r\n");
    return true;
}

/* -------------------------------------------------------------------------- */
/* SEND JSON TO BACKEND                                                        */
/* -------------------------------------------------------------------------- */

static void send_json_to_server(void)
{
    char json_payload[512];

    char http_req[1024];

    char cmd[128];

    /* -------------------------------------------------- */
    /* CREATE JSON PAYLOAD                                */
    /* -------------------------------------------------- */

   snprintf(json_payload,
             sizeof(json_payload),

             "{"
             "\"device_id\":\"%s\","
             "\"latitude\":%.6f,"
             "\"longitude\":%.6f,"
             "\"altitude\":%.2f,"
             "\"speed\":%.2f,"
              "\"pitch\":%.2f,"
             "\"roll\":%.2f,"
             "\"vibration\":%.2f"
             "}",

             dev_id,
             latitude,
             longitude,
             altitude,
             speed,
             pitch,
             roll,
             vibration);

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" JSON PAYLOAD\r\n");
    printk("==================================================\r\n");

    printk("%s\r\n", json_payload);

    /* -------------------------------------------------- */
    /* OPEN TCP CONNECTION                                */
    /* -------------------------------------------------- */

    snprintf(cmd,
             sizeof(cmd),
             "AT+QIOPEN=1,0,\"TCP\",\"%s\",%d,0,1",
             SERVER_IP,
             SERVER_PORT);

    ec_cmd(cmd, 5000);

    /* -------------------------------------------------- */
    /* CREATE HTTP REQUEST                                */
    /* -------------------------------------------------- */

    int http_len = snprintf(http_req,
                            sizeof(http_req),

        "POST %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Content-Type: application/json\r\n"
        "Connection: close\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s",

        HTTP_PATH,
        SERVER_IP,
        SERVER_PORT,
        strlen(json_payload),
        json_payload);

    snprintf(cmd,
             sizeof(cmd),
             "AT+QISEND=0,%d",
             http_len);

    ec_cmd(cmd, 2000);

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" SENDING DATA TO BACKEND\r\n");
    printk("==================================================\r\n");

    for (int i = 0; i < http_len; i++) {

        uart_poll_out(ec200_uart, http_req[i]);
    }

    /* CTRL + Z */

    uart_poll_out(ec200_uart, 0x1A);

    k_msleep(7000);

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" DATA SENT SUCCESSFULLY\r\n");
    printk("==================================================\r\n");

    ec_cmd("AT+QICLOSE=0", 2000);
}

/* -------------------------------------------------------------------------- */
/* MAIN                                                                        */
/* -------------------------------------------------------------------------- */

int main(void)
{
    char *rx_msg;

    ConfigureLora();

    ec200_init();

    printk("\r\n");
    printk("==================================================\r\n");
    printk(" LORA RECEIVER STARTED\r\n");
    printk("==================================================\r\n");

    while (1)
    {
        /* -------------------------------------------------- */
        /* RECEIVE LORA DATA                                  */
        /* -------------------------------------------------- */

        rx_msg = receiveData();

        if (rx_msg == NULL) {

            k_sleep(K_MSEC(100));
            continue;
        }

        printk("\r\n");
        printk("==================================================\r\n");
        printk(" RAW LORA DATA\r\n");
        printk("==================================================\r\n");

        printk("%s\r\n", rx_msg);

        /* -------------------------------------------------- */
        /* PARSE STRING TO VARIABLES                          */
        /* -------------------------------------------------- */

        if (parse_lora_data(rx_msg))
        {
            /* -------------------------------------------------- */
            /* SEND TO BACKEND                                    */
            /* -------------------------------------------------- */

            send_json_to_server();
        }

        k_sleep(K_SECONDS(1));
    }

    return 0;
}