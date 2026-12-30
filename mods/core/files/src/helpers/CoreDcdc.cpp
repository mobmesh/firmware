#include <helpers/CoreIntegration.h>

#if defined(NRF52_PLATFORM) && defined(MOBMESH_NRF52_DCDC)
#include <nrf_soc.h>
#include <nrf_sdm.h>

// Same sequence as upstream's NRF52BoardDCDC::begin(), which these boards' begin() never calls.
void coreBeforeRadioInit() {
  uint8_t sd_on = 0;
  sd_softdevice_is_enabled(&sd_on);
  if (sd_on) sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE);
  else NRF_POWER->DCDCEN = 1;
}
#else
void coreBeforeRadioInit() {}
#endif
