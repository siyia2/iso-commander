// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file progress.cppm
 * @brief Operation progress counters, display options and rendering entry points.
 */

export module isocmd.frontend.common.output.bar.progress;

import std;
import isocmd.backend.ops.shared.results;

export {
	/**
	 * @brief Progress inputs; borrowed counters and flags must outlive the renderer.
	 */
	struct ProgressBarContext {
		std::atomic<std::size_t>* completedBytes;
		std::size_t totalBytes;
		std::atomic<std::size_t>* completedTasks;
		std::atomic<std::size_t>* failedTasks;
		std::size_t totalTasks;
		std::atomic<bool>* isComplete;
		bool* verbose;
		std::string operation;
		std::string header = "";
		std::atomic<std::size_t>* skippedTasks = nullptr;
		std::atomic<std::size_t>* cancelledTasks = nullptr;
		bool syntheticTaskBytes = false;
	};

	/**
	 * @brief Renders a visual progress bar based on byte count and task completion.
	 * - An optional skipped-task counter advances progress without adding successes.
	 * - An optional cancelled-task counter excludes cancelled failures from final task progress.
	 */
	void displayProgressBarWithSize(const ProgressBarContext& context);

	/**
	 * @brief Starts the progress renderer on a dedicated thread.
	 *
	 * Copies the operation and header strings into the thread's argument storage,
	 * just like constructing std::thread directly. Counter and verbose pointers
	 * retain their existing lifetimes; the caller must join the returned thread.
	 */
	std::thread launchProgressBar(ProgressBarContext context);

	/**
	 * @brief Select the progress header and terminal behavior for the calling interface.
	 */
	enum class ProgressMode {
		Cli,
		MountList,
		Conversion,
		FileOperation
	};

	/** @brief Own the batch counters until the renderer has joined, including on scope exit. */
	class BatchProgress {
		std::atomic<bool> complete{false};
		std::thread renderer;
		const bool interactive;

	public:
		OperationBatchResults results;

		/**
		 * @brief Configure the operation header and launch progress reporting unless silent.
		 */
		BatchProgress(ProgressMode mode, std::string_view operation, std::size_t count, std::size_t bytes,
			bool& verbose, bool silent = false);

		/**
		 * @brief Finalize the progress display and restore the editor.
		 */
		void finish();

		/**
		 * @brief Finish the batch and join its progress renderer on scope exit.
		 */
		~BatchProgress() {
			finish();
		}
	};
}
