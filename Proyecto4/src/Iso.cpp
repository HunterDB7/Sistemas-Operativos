// Modo de preparacion desde ISO (integrante 2)
//
// Pasos que faltan:
//  1. verificarDispositivo() y desmontarDispositivo()
//  2. crear la tabla de particiones (c.particion: MBR o GPT)
//  3. formatear (c.fs, c.etiqueta, c.unidad, c.rapido)
//  4. copiar los archivos de la ISO (c.img.ruta)
//  5. instalar lo necesario para arrancar (c.destino: BIOS o UEFI)
//  6. sincronizar y verificar
// Usar ponerEtapa() para el progreso, revisar p.cancelar y terminar con terminar().

#include "Config.hpp"

bool prepararIso(const Config& c, Progreso& p) {
    ponerEtapa(p, "Modo ISO", 0);
    terminar(p, false, "El modo ISO todavia no esta implementado");
    return false;
}
