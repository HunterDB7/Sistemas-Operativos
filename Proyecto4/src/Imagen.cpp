// Lee informacion de la imagen: tamano, si es ISO, si es hibrida y como arranca

#include <cstring>
#include <fstream>

#include "Config.hpp"

// Lee n bytes desde la posicion pos (si no hay datos quedan en cero)
static void leerBloque(std::ifstream& f, long long pos, unsigned char* buf, int n) {
    memset(buf, 0, n);
    f.clear();
    f.seekg(pos);
    f.read((char*)buf, n);
}

// Numero de 4 bytes en little endian
static unsigned int le32(const unsigned char* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24);
}

// Recorre los directorios de la ISO buscando archivos de 4 GB o mas.
// En ISO9660 esos archivos se guardan en varias partes (bandera 0x80).
static bool buscarGrandes(std::ifstream& f, unsigned int lba, unsigned int tam, int nivel) {
    if (nivel > 8 || tam == 0 || tam > 16 * 1024 * 1024) return false;

    std::vector<unsigned char> dir(tam);
    leerBloque(f, (long long)lba * 2048, dir.data(), tam);

    unsigned int pos = 0;
    while (pos < tam) {
        int largo = dir[pos];
        if (largo == 0) {                       // fin del sector, pasar al siguiente
            pos = (pos / 2048 + 1) * 2048;
            continue;
        }
        if (pos + largo > tam) break;

        unsigned char* r = &dir[pos];
        int banderas = r[25];
        bool puntoOPuntoPunto = (r[32] == 1 && (r[33] == 0 || r[33] == 1));

        if (!puntoOPuntoPunto) {
            if (banderas & 0x80) return true;   // archivo de 4 GB o mas
            if ((banderas & 0x02) && buscarGrandes(f, le32(r + 2), le32(r + 10), nivel + 1)) {
                return true;                    // subdirectorio
            }
        }
        pos += largo;
    }
    return false;
}

bool leerImagen(const std::string& ruta, Imagen& img) {
    std::ifstream f(ruta, std::ios::binary);
    if (!f) return false;

    img = Imagen();
    img.ruta = ruta;
    size_t barra = ruta.find_last_of('/');
    img.nombre = (barra == std::string::npos) ? ruta : ruta.substr(barra + 1);

    f.seekg(0, std::ios::end);
    img.tamano = f.tellg();
    if (img.tamano <= 0) return false;

    unsigned char buf[2048];

    // Firma 55 AA al final del primer sector: tiene MBR (imagen hibrida)
    leerBloque(f, 0, buf, 512);
    img.hibrida = (buf[510] == 0x55 && buf[511] == 0xAA);

    // Tabla GPT en el sector 1: normalmente trae particion EFI
    leerBloque(f, 512, buf, 8);
    if (memcmp(buf, "EFI PART", 8) == 0) img.arrancaUefi = true;

    // Descriptor de volumen ISO9660 en el sector 16
    leerBloque(f, 16 * 2048, buf, 2048);
    img.esIso = (memcmp(buf + 1, "CD001", 5) == 0);

    if (img.esIso) {
        // El directorio raiz esta en el byte 156 del descriptor
        img.archivoGrande = buscarGrandes(f, le32(buf + 156 + 2), le32(buf + 156 + 10), 0);

        // El Torito (sector 17) dice si arranca en BIOS (plataforma 0) o UEFI (0xEF)
        leerBloque(f, 17 * 2048, buf, 2048);
        if (memcmp(buf + 7, "EL TORITO SPECIFICATION", 23) == 0) {
            unsigned int catalogo = le32(buf + 0x47);
            leerBloque(f, (long long)catalogo * 2048, buf, 2048);

            if (buf[1] == 0) img.arrancaBios = true;
            if (buf[1] == 0xEF) img.arrancaUefi = true;

            // Las demas secciones del catalogo empiezan con 0x90 o 0x91
            for (int i = 64; i < 2048; i += 32) {
                if (buf[i] == 0x90 || buf[i] == 0x91) {
                    if (buf[i + 1] == 0) img.arrancaBios = true;
                    if (buf[i + 1] == 0xEF) img.arrancaUefi = true;
                }
            }
        }
    } else if (img.hibrida) {
        img.arrancaBios = true;   // imagen de disco (.img) con MBR
    }
    return true;
}
