// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file draining.cpp
 * @brief Background cleanup thread ownership and device reservations after USB write cancellation.
 *
 * Cancelled writes may require background I/O cleanup. Thread handles and
 * device reservations use separate mutexes so cleanup workers can release
 * reservations while joinAll() waits for them.
 */

module isocmd.backend.write2usb.state.draining;

import std;


DrainingThreadManager g_drainingManager;

/**
 * @brief Registers a cleanup thread for later joining.
 * @param t Thread handle whose ownership is transferred to the manager.
 */
void DrainingThreadManager::add(std::thread&& t) {
	std::lock_guard<std::mutex> lock(mtx);
	threads.emplace_back(std::move(t));
}

/**
 * @brief Joins all registered cleanup threads and clears the thread list.
 * @note Holds the thread-list mutex throughout the wait, but leaves the
 *       reservation mutex available to cleanup workers. Workers must not
 *       register or join threads through this manager during the wait.
 */
void DrainingThreadManager::joinAll() {
	std::lock_guard<std::mutex> lock(mtx);
	for (auto& t : threads) {
		if (t.joinable()) {
			t.join();
		}
	}
	threads.clear();
}

/**
 * @brief Adds one device reservation and publishes pending cleanup.
 * @param device Exact device path used as the reservation key.
 * @note Multiple reservations for the same path are tracked separately.
 */
void DrainingThreadManager::reserveDevice(const std::string& device) {
	std::lock_guard lock(devicesMutex);
	drainingDevices.insert(device);
	g_drainingCancelled.store(true, std::memory_order_release);
}

/**
 * @brief Removes one matching reservation, if present, and publishes the remaining drain state.
 * @param device Exact device path used when reserving the target.
 * @note The global draining flag remains set until all reservations are released.
 */
void DrainingThreadManager::releaseDevice(const std::string& device) {
	std::lock_guard lock(devicesMutex);
	const auto it = drainingDevices.find(device);
	if (it != drainingDevices.end()) {
		drainingDevices.erase(it);
	}
	g_drainingCancelled.store(!drainingDevices.empty(), std::memory_order_release);
}

/**
 * @brief Checks whether the device path has any outstanding cleanup reservations.
 * @param device Exact device path to look up.
 * @return true if reserved by this process; false otherwise.
 * @note Does not query kernel writeback, mounts or other processes.
 */
bool DrainingThreadManager::isDeviceDraining(const std::string& device) {
	std::lock_guard lock(devicesMutex);
	return drainingDevices.contains(device);
}
