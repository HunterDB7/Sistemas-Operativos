// Datos compartidos entre la interfaz, el modo raw y el modo ISO
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

enum Modo { MODO_RAW, MODO_ISO };
enum Particion { PART_MBR, PART_GPT };
enum Destino { DEST_BIOS, DEST_UEFI };
enum SistemaArchivos { FS_FAT32, FS_NTFS };

// Una memoria USB
struct Dispositivo {
    std::string nombre;     // ej: sdb
    std::string ruta;       // ej: /dev/sdb
    long long tamano = 0;   // en bytes
    std::string modelo;
    std::string serial;
};

// La imagen elegida
struct Imagen {
    std::string ruta;
    std::string nombre;
    long long tamano = 0;
    bool esIso = false;         // tiene sistema de archivos ISO9660
    bool hibrida = false;       // tiene MBR, se puede escribir en bruto y arrancar
    bool arrancaBios = false;
    bool arrancaUefi = false;
    bool archivoGrande = false; // tiene algun archivo de 4 GB o mas
};

// Configuracion que se arma en la interfaz
struct Config {
    Dispositivo disp;
    Imagen img;
    bool hayDisp = false;
    bool hayImg = false;
    Modo modo = MODO_RAW;
    Particion particion = PART_MBR;
    Destino destino = DEST_UEFI;
    SistemaArchivos fs = FS_FAT32;
    std::string etiqueta = "USB";
    int unidad = 0;         // unidad de asignacion en bytes, 0 = por defecto
    bool rapido = true;     // formato rapido o completo
};

// Estado de la operacion (lo escribe el hilo de trabajo y lo lee la interfaz)
struct Progreso {
    std::mutex m;
    std::string etapa;
    int porcentaje = 0;
    std::string mensaje;              // resultado final o error
    bool exito = false;
    std::atomic<bool> cancelar{false};
    std::atomic<bool> terminado{false};
};

// Validacion.cpp
void ponerEtapa(Progreso& p, const std::string& etapa, int porcentaje);
void terminar(Progreso& p, bool exito, const std::string& mensaje);
std::string textoTamano(long long bytes);
std::string validar(const Config& c);   // "" si todo esta bien, si no el motivo

// Dispositivos.cpp
std::string ejecutar(const std::string& comando);
std::vector<Dispositivo> listarDispositivos();
bool verificarDispositivo(const Dispositivo& d);
bool desmontarDispositivo(const Dispositivo& d);

// Imagen.cpp
bool leerImagen(const std::string& ruta, Imagen& img);

// Raw.cpp (integrante 1)
bool escribirRaw(const Config& c, Progreso& p);

// Iso.cpp (integrante 2)
bool prepararIso(const Config& c, Progreso& p);
