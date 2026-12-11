#pragma once
#include <cstdint>
#include "steering_trace_core.h"

namespace mc::steering_trace {
void RampLoaded(double value);
void Accumulator(double value);
extern Gate gate;
void Configure(bool on);
void Begin();
void End(uint8_t* base);
void Pad(int16_t lx);
void ControlBegin(uint8_t* base, uint32_t control);
void ControlEnd(uint8_t* base, uint32_t control);
void RampBegin(uint8_t* base, uint32_t control, double target);
void RampEnd(double result);
void Branch(int branch, double rate);
void EncodeBegin(uint8_t* base, uint32_t control);
void EncodeEnd(uint8_t* base, uint32_t control);
void Vehicle(uint8_t* base, uint32_t vehicle);
}
