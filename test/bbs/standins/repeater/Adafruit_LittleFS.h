#pragma once
#include "../Stream.h"
#include <algorithm>
#include <math.h>
using Adafruit_LittleFS = Files;
template <class A, class B> auto min(A a, B b) -> decltype(a + b) { return a < b ? a : b; }
template <class A, class B> auto max(A a, B b) -> decltype(a + b) { return a > b ? a : b; }
template <class T, class A, class B> T constrain(T x, A low, B high) { return x < low ? low : x > high ? high : x; }
inline char* ltoa(long n, char* to, int) { sprintf(to, "%ld", n); return to; }
uint32_t xTaskGetTickCount();   // of FreeRTOS, 1024 a second
namespace Adafruit_LittleFS_Namespace { }
