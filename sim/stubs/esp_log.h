#pragma once
#include <stdio.h>
#define ESP_LOGE(tag, ...) (fprintf(stderr, "%s: ", tag), fprintf(stderr, __VA_ARGS__), fputc(10, stderr))
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI(tag, ...)
