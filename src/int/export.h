#ifndef FALLOUT_INT_EXPORT_H_
#define FALLOUT_INT_EXPORT_H_

#include "int/intrpret.h"

namespace fallout {

int exportStoreVariable(Program* program, const char* identifier, ProgramValue& value);
int exportFetchVariable(Program* program, const char* name, ProgramValue& value);
int exportExportVariable(Program* program, const char* identifier);
void initExport();
void exportClose();
Program* exportFindProcedure(const char* identifier, int* addressPtr, int* argumentCountPtr);
int exportExportProcedure(Program* program, const char* identifier, int address, int argumentCount);
void exportClearAllVariables();
// Coop: the shared variables holding numbers, walked / set by name (the demo's saves).
void exportForEachNumber(void (*fn)(const char* name, int opcode, int value, void* context), void* context);
bool exportSetNumber(const char* name, int opcode, int value);
bool exportGetNumber(const char* name, int* value);

} // namespace fallout

#endif /* FALLOUT_INT_EXPORT_H_ */
