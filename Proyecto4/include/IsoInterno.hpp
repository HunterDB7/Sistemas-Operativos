// Declaraciones internas compartidas entre los submodulos del modo ISO
#pragma once

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <string>
#include <sys/types.h>
#include <vector>

#include "Config.hpp"

namespace iso_interno {

constexpr uint64_t BLOQUE_COPIA   = 1024ULL * 1024ULL;        // 1 MiB
constexpr uint64_t BLOQUE_BORRADO = 4ULL * 1024ULL * 1024ULL; // 4 MiB
constexpr uint64_t LIMITE_FAT32   = 4294967295ULL;            // 4 GiB - 1
constexpr uint64_t MARGEN_ESPACIO = 16ULL * 1024ULL * 1024ULL;

struct ArchivoCopiado {
    std::string rutaRelativa;
    uint64_t tamano = 0;
    uint64_t hash   = 0;
};

struct InfoArranqueBios {
    bool usaSyslinux = false;
    std::string dirRelSyslinux;
    bool instalado = false;
};

// Desmonta y elimina puntos de montaje temporales automaticamente al salir
struct RecursosTemporales {
    std::string dirIso;
    std::string dirUsb;
    bool isoMontada = false;
    bool usbMontada = false;

    void desmontarUsb();
    void desmontarIso();
    ~RecursosTemporales();
};

// --- IsoSistema.cpp ---
std::string errorSistema(const std::string& que, int err = errno);
std::string recortarTexto(std::string s);
std::string aMinusculas(std::string s);
uint16_t le16(const unsigned char* p);
uint32_t le32(const unsigned char* p);
uint64_t fnv1aActualizar(uint64_t hash, const unsigned char* datos, size_t n);
std::string rutaParticion(const std::string& disco, int num);
bool escribirTodo(int fd, const void* buf, size_t n);
ssize_t leerBloque(int fd, void* buf, size_t n);
std::string buscarBinario(const std::string& nombre);
int ejecutarComando(const std::vector<std::string>& args,
                    const std::string& entradaStdin,
                    std::string& salida,
                    Progreso& p);
std::string crearDirTemporal(const char* prefijo);
std::filesystem::path buscarInsensible(const std::filesystem::path& base,
                                       const std::vector<std::string>& partes);
bool montarParticionUsb(const std::string& partRuta, const std::string& dirUsb,
                        SistemaArchivos fsTipo, bool soloLectura,
                        std::string& detalleError, Progreso& p);

// --- IsoDisco.cpp ---
bool limpiarCabecerasDisco(const std::string& discoRuta, uint64_t tamDisco, std::string& errMsg);
bool crearTablaParticiones(const Config& c, Progreso& p, std::string& errMsg);
bool formatearParticion(const Config& c, const std::string& partRuta,
                        Progreso& p, std::string& errMsg);

// --- IsoArranque.cpp ---
bool configurarArranqueUefi(const Config& c, const std::filesystem::path& dirUsb,
                            Progreso& p, std::string& errMsg);
bool prepararArranqueBiosMontado(const Config& c, const std::filesystem::path& dirUsb,
                                 InfoArranqueBios& info, Progreso& p, std::string& errMsg);
bool finalizarSyslinuxDesmontado(const Config& c, const std::string& partRuta,
                                 const InfoArranqueBios& info, Progreso& p, std::string& errMsg);

// --- IsoVerificacion.cpp ---
bool copiarArchivoUnico(const std::filesystem::path& origen, const std::filesystem::path& destino,
                        uint64_t& copiadosGlobales, uint64_t totalGlobal,
                        uint64_t& hashOut, uint64_t& tamanoOut,
                        Progreso& p, std::string& errMsg);
bool copiarArbolSimple(const std::filesystem::path& origenDir,
                       const std::filesystem::path& destinoDir,
                       Progreso& p, std::string& errMsg);
void vaciarCacheBloque(const std::string& rutaDev);
bool verificarEstructuraDisco(const Config& c, const std::string& partRuta, std::string& errMsg);
bool verificarArchivosCopiados(const Config& c, const std::filesystem::path& dirUsb,
                               const std::vector<ArchivoCopiado>& archivos,
                               uint64_t totalBytes, Progreso& p, std::string& errMsg);

} // namespace iso_interno
