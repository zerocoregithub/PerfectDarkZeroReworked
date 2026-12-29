#pragma once
#include <cstdint>
void PDZ_RestoreBob(uint8_t*,uint32_t,uint32_t,double&,double&);
void PDZ_RestoreViewmodel(uint8_t*,uint32_t,double&,double&);
void PDZ_RestoreDodgeObserve(uint8_t*,uint32_t,uint32_t,double);
double PDZ_RestoreDodgeVelocity(uint8_t*,uint32_t,uint32_t,double,double&,double&);
