// Reglas para saber si la configuracion se puede usar, y funciones de ayuda

#include <cstdio>

#include "Config.hpp"

void ponerEtapa(Progreso& p, const std::string& etapa, int porcentaje) {
    std::lock_guard<std::mutex> l(p.m);
    p.etapa = etapa;
    p.porcentaje = porcentaje;
}

void terminar(Progreso& p, bool exito, const std::string& mensaje) {
    {
        std::lock_guard<std::mutex> l(p.m);
        p.exito = exito;
        p.mensaje = mensaje;
    }
    p.terminado = true;
}

std::string textoTamano(long long bytes) {
    char t[32];
    if (bytes >= 1000000000LL) snprintf(t, sizeof(t), "%.1f GB", bytes / 1e9);
    else snprintf(t, sizeof(t), "%.0f MB", bytes / 1e6);
    return t;
}

std::string validar(const Config& c) {
    if (!c.hayDisp) return "Selecciona un dispositivo USB";
    if (!c.hayImg) return "Selecciona una imagen";
    if (c.img.tamano > c.disp.tamano) {
        return "La imagen (" + textoTamano(c.img.tamano) + ") no cabe en la USB (" +
               textoTamano(c.disp.tamano) + ")";
    }

    // Escritura en bruto: se copia la imagen tal cual
    if (c.modo == MODO_RAW) {
        if (c.img.esIso && !c.img.hibrida) {
            return "La ISO no es hibrida, escrita en bruto no arranca. Usa el modo ISO";
        }
        return "";
    }

    // Preparacion desde ISO
    if (!c.img.esIso) return "El modo ISO necesita un archivo ISO";
    if (c.destino == DEST_BIOS && !c.img.arrancaBios) return "La ISO no tiene arranque BIOS";
    if (c.destino == DEST_UEFI && !c.img.arrancaUefi) return "La ISO no tiene arranque UEFI";
    if (c.particion == PART_GPT && c.destino == DEST_BIOS) return "GPT se usa con UEFI, para BIOS usa MBR";
    if (c.destino == DEST_UEFI && c.fs != FS_FAT32) return "El firmware UEFI solo lee FAT32";
    if (c.fs == FS_FAT32 && c.img.archivoGrande) return "La ISO tiene archivos de 4 GB o mas y FAT32 no los permite";
    if (c.etiqueta.empty()) return "La etiqueta no puede estar vacia";
    if (c.fs == FS_FAT32 && c.etiqueta.size() > 11) return "En FAT32 la etiqueta tiene maximo 11 caracteres";
    if (c.fs == FS_NTFS && c.etiqueta.size() > 32) return "En NTFS la etiqueta tiene maximo 32 caracteres";
    if (c.fs == FS_FAT32 && c.unidad > 32768) return "FAT32 permite unidades de hasta 32 KB";
    return "";
}
