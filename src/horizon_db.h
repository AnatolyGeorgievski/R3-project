/* Чтение полки Люсьена.
 * horizon_ask печатает первую строку запроса: счёт и путь каталога.
 * Базы нет или слово не найдено — ничего не печатает, код 1.
 * Строка напечатана — код 0.
 * В сборку project не входит, пока эта строка не совпала с прогоном horizon-db.
 */
#ifndef HORIZON_DB_H
#define HORIZON_DB_H
int horizon_ask(const char *db, const char *word);
#endif
