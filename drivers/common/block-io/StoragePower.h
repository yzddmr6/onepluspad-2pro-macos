// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// Register a storage participant with its actual parent. The caller retains
// the storage hold until this participant confirms a successful freeze.
template<class Driver, class Parent, class States>
int joinStoragePower(Driver *driver, Parent *parent, States states, unsigned count, unsigned on)
{
  driver->PMinit();
  int result = parent->addPowerChild(driver);
  if (!result) result = driver->registerPowerDriver(driver, states, count);
  if (!result) result = driver->changePowerStateTo(on);
  if (result) driver->PMstop();
  return result;
}
