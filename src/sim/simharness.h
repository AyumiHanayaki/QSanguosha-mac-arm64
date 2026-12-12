#ifndef _SIMHARNESS_H
#define _SIMHARNESS_H

// Headless AI-vs-AI simulation harness (bug hunting only).
// Compiled in only when CMake option QSGS_SIM_HARNESS is ON; the shipped game
// does not contain any of this.

#ifdef QSGS_SIM_HARNESS
class QObject;
class MainWindow;

// Run "-sim" mode. Returns the process exit code.
int qsgsRunSimulation();

// "-simgui" mode: one game with the real client UI (MainWindow, RoomScene)
// connected over TCP to an in-process server; the human seat is put on
// auto-play (trust) and the rest are robots. Returns immediately; the game
// runs in the application event loop and the process exits when it is over.
void qsgsStartSimulationGui(MainWindow *mainWindow);

// Re-seed qrand()/rand() of the calling thread from the room's "sim_seed"
// property (no-op if the room is not a simulation room). salt distinguishes
// threads so they do not share a sequence.
void qsgsSimSeedThread(const QObject *room, unsigned int salt);
#endif

#endif
