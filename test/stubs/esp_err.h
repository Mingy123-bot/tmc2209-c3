#pragma once
#include <stdio.h>
#include <stdlib.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERROR_CHECK(x) do { esp_err_t _e = (x); \
    if (_e != ESP_OK) { fprintf(stderr, "ESP_ERROR_CHECK(%s) = %d\n", #x, _e); abort(); } } while (0)
