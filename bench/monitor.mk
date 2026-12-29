# SPDX-License-Identifier: GPL-3.0-or-later
# Use after the repository Makefile. Both revisions use the same benchmark driver.
# Align normal build rows with the monitor fixture's TEST CXX label.
TEST_PAD := $(if $(filter benchmark-monitor benchmark-core benchmark-rendering,$(MAKECMDGOALS)), ,$(TEST_PAD))

monitor_dir := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
monitor_objects := $(OBJ_DIR)/mod/isocmd/backend/platform/posix.o \
                   $(OBJ_DIR)/mod/isocmd/backend/write2usb/device/discovery.o \
                   $(OBJ_DIR)/mod/isocmd/frontend/tui/write2usb/monitor.o

.PHONY: benchmark-monitor
benchmark-monitor: $(TEST_MONITOR_OBJ) $(monitor_objects)
	@echo "  TEST CXX bench/monitor.cpp"
	$(Q)$(CXX) $(CXXFLAGS) $(MODFLAGS) -iquote . -c "$(monitor_dir)monitor.cpp" -o $(OBJ_DIR)/bench-monitor.o
	@echo "  TEST CXX src/backend/write2usb/device/discovery.cpp (benchmark)"
	$(Q)$(CXX) $(CXXFLAGS) $(MODFLAGS) -c src/backend/write2usb/device/discovery.cpp -o $(OBJ_DIR)/bench-discovery.o
	@echo "  TEST LD  $(OBJ_DIR)/bench-monitor"
	$(Q)$(CXX) $(LDFLAGS) $(STD_MODULE_OBJ) $(monitor_objects) $(TEST_MONITOR_OBJ) \
		$(OBJ_DIR)/bench-discovery.o $(OBJ_DIR)/bench-monitor.o -o $(OBJ_DIR)/bench-monitor

# Use the same release objects as the application, excluding its main().
.PHONY: benchmark-core
benchmark-core: $(STD_MODULE_OBJ) $(STD_MODULE_GCM) $(TEST_LIB_OBJS) $(UNITY_STAMP)
	@echo "  TEST CXX bench/core.cpp"
	$(Q)$(CXX) $(CXXFLAGS) $(MODFLAGS) -iquote . $(BENCH_DB_FLAG) -c "$(monitor_dir)core.cpp" -o $(OBJ_DIR)/bench-core.o
	@echo "  TEST LD  $(OBJ_DIR)/bench-core"
	$(Q)$(CXX) $(LDFLAGS) $(STD_MODULE_OBJ) $(TEST_LIB_OBJS) $(OBJ_DIR)/bench-core.o -o $(OBJ_DIR)/bench-core $(LIBS)

# Link only the production width module for the in-memory rendering cases.
render_objects := $(OBJ_DIR)/mod/isocmd/frontend/util/terminal/textWidth.o \
                  $(OBJ_DIR)/frontend/util/terminal/textWidth.o

.PHONY: benchmark-rendering
benchmark-rendering: $(render_objects)
	@echo "  TEST CXX bench/rendering.cpp"
	$(Q)$(CXX) $(CXXFLAGS) $(MODFLAGS) $(BENCH_RENDER_FLAG) -c "$(monitor_dir)rendering.cpp" -o $(OBJ_DIR)/bench-rendering.o
	@echo "  TEST LD  $(OBJ_DIR)/bench-rendering"
	$(Q)$(CXX) $(LDFLAGS) $(STD_MODULE_OBJ) $(render_objects) $(OBJ_DIR)/bench-rendering.o -o $(OBJ_DIR)/bench-rendering

# Reuse the isolated, synchronized application fixture for PTY timings.
.PHONY: benchmark-empty-submissions
benchmark-empty-submissions: $(TEST_MENU_BIN)
