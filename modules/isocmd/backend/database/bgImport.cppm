// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file bgImport.cppm
 * @brief Background ISO discovery and database import.
 */

export module isocmd.backend.database.bgImport;

import std;
import isocmd.backend.infra.refreshState;

/**
 * @brief Scan saved folders and persist discovered ISO paths on a background worker.
 *
 * The caller starts the worker. On completion, the worker clears the running
 * flag and notifies waiters through the shared refresh state.
 */
export void backgroundDatabaseImport(std::shared_ptr<RefreshState> state);
