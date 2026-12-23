#ifndef KRT_CONSOLE_UTILS_H
#define KRT_CONSOLE_UTILS_H

#define KRT_COL_RESET "\033[0m"
#define KRT_COL_BOLD "\033[1m"
#define KRT_COL_GREEN "\033[32m"
#define KRT_COL_RED "\033[31m"
#define KRT_COL_CYAN "\033[36m"
#define KRT_COL_YELLOW "\033[33m"
#define KRT_COL_GRAY "\033[90m"
#define KRT_COL_MAGENTA "\033[35m"
#define KRT_COL_BLUE "\033[34m"

#define KRT_ANSI_CURSOR_UP "\033[F"
#define KRT_ANSI_CLEAR_LINE "\033[K"
#define KRT_ANSI_SAVE_CURSOR "\033[s"
#define KRT_ANSI_RESTORE_CURSOR "\033[u"

/** @brief Report whether colored console output is enabled for this process. @return Non-zero when color is enabled. */
int KrtConsoleSupportsColor(void);
/** @brief Enable or disable colored console output. @param enabled Non-zero to enable color, zero to disable it. */
void KrtConsoleSetColorEnabled(int enabled);
/** @brief Wrap an ANSI color code so it is emitted only when color is enabled. @param code ANSI escape sequence. @return The code when color is enabled, otherwise an empty string. */
const char* KrtColor(const char* code);

#endif
