// McBopomofo's ParselessLM, PhraseReplacementMap and UserPhrasesLM include this but call nothing from
// it: they map files through MemoryMappedFile. Big System has no POSIX headers, so it stays empty.
#pragma once
