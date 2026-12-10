#ifndef OGLES2_NATIVE_PROGRAM_H
#define OGLES2_NATIVE_PROGRAM_H

#include "ogles2_internal.h"
#include <stdint.h>

enum OGLES2NativeSymbolKind {
    OGLES2_NATIVE_ATTRIBUTE = 1,
    OGLES2_NATIVE_UNIFORM,
    OGLES2_NATIVE_SAMPLER
};

struct OGLES2NativeSymbol {
    const char *name;
    enum OGLES2NativeSymbolKind kind;
    uint32_t type, array_size, location;
    uint32_t placement[2]; /* Attribute and sampler slots, or uniform bytes. */
};

/* A compiler-format decoder supplies validated, borrowed symbol records.
 * The linked image owns its names and state after reflection returns. */
struct OGLES2NativeReflection {
    const char *name;
    const void *symbols;
    BOOL (*get_symbol)(const void *symbols, ULONG index, struct OGLES2NativeSymbol *symbol);
    ULONG count;
    UWORD uniform_words[2];
    UWORD active_inputs;
    BOOL has_input_mask;
};

struct OGLES2NativeImage {
    struct OGLES2Image image;
    struct OGLES2RTGDraw *rtg_owner;
    ULONG rtg_handle;
    struct Library *card;
    void *binary;
    ULONG bytes;
    struct OGLES2Share *share;
    UBYTE location[OGLES2_MAX_VERTEX_ATTRIBS];
};

struct OGLES2NativeImage *ogles2_reflect_native(const struct OGLES2NativeReflection *reflection);
BOOL ogles2_bind_native_image(struct OGLES2Program *program, const struct OGLES2NativeImage *image);

#endif
