CXX = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -Werror -pthread -Iinclude
LDFLAGS = -pthread -lncurses -lrt

BIN_DIR = build
LOG_DIR = logs
RES_DIR = resultados
LOGPULSE = $(BIN_DIR)/logpulse
LOGGEN = $(BIN_DIR)/loggen
SAMPLE_LOG = $(LOG_DIR)/access_test.log

LOGPULSE_SRCS = src/main_stub.cpp src/coordinator.cpp src/pipeline.cpp src/parser.cpp \
                src/metrics.cpp src/reader.cpp src/ui.cpp src/csv_export.cpp

.PHONY: all clean run gen medir comparar tsan

all: $(LOGGEN) $(LOGPULSE)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(LOG_DIR):
	mkdir -p $(LOG_DIR)

$(LOGGEN): src/loggen.cpp | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

$(LOGPULSE): $(LOGPULSE_SRCS) include/*.h | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(LOGPULSE_SRCS) -o $@ $(LDFLAGS)

gen: $(LOGGEN) | $(LOG_DIR)
	./$(LOGGEN) -n 1000000 -o $(SAMPLE_LOG)

run: $(LOGPULSE)
	./$(LOGPULSE)

# Lineas por segundo con 1, 2, 4 y 8 hilos -> resultados/hilos.csv
medir: $(LOGPULSE)
	bash scripts/medir_hilos.sh $(SAMPLE_LOG)

# mmap contra read: tiempo, fallos de pagina y RSS -> resultados/mmap.csv
comparar: $(LOGPULSE)
	bash scripts/comparar_mmap.sh $(SAMPLE_LOG)

# Binario con ThreadSanitizer (sin -Werror: tsan emite avisos propios)
tsan: | $(BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -pthread -Iinclude -fsanitize=thread -g -O1 \
	    $(LOGPULSE_SRCS) -o $(BIN_DIR)/logpulse_tsan $(LDFLAGS)

clean:
	rm -rf $(BIN_DIR) $(LOG_DIR) $(RES_DIR)
