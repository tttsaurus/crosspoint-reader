#pragma once

#include "SerialTypes.h"

#if defined(CROSSPOINT_SERIAL_READER)
namespace SerialReader::Policy {

AdmissionDecision admit(const ResourceSnapshot& resources, bool wasAdmitted);
bool canFit(uint64_t globalUsed, uint64_t bookUsed, uint64_t incoming, const CacheLimits& limits);
uint64_t sdReserve(uint64_t totalBytes, const CacheLimits& limits);

}  // namespace SerialReader::Policy
#endif
