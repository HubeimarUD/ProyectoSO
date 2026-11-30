#pragma once
#include "coordinator.h"
#include "reader.h"

namespace logpulse {

struct PanelOptions {
    int    threads = 4;
    Source src     = Source::Read;
};

// Panel ncurses: se redibuja al menos una vez por segundo leyendo la memoria compartida
// a traves del coordinador. Teclas: q salir, p pausar/reanudar, e exportar CSV.
// Vuelve cuando el usuario pulsa q o llega SIGINT/SIGTERM; siempre deja la terminal restaurada.
// Devuelve 0 si salio por tecla o por fin de los trabajadores, 130 si fue por senal.
int run_panel(Coordinator& coord, const PanelOptions& opt);

}  // namespace logpulse
