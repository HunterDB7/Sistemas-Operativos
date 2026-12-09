// Interfaz del preparador de USB booteables (ncurses)

#include <ncurses.h>
#include <unistd.h>

#include <thread>

#include "Config.hpp"

Config config;
Progreso progreso;
std::string mensaje;   // aviso que se muestra abajo en la pantalla

const int NUM_CAMPOS = 10;
const char* nombres[NUM_CAMPOS] = {
    "Dispositivo", "Imagen", "Modo", "Esquema de particion", "Destino de arranque",
    "Sistema de archivos", "Etiqueta", "Unidad de asignacion", "Formato", "[ INICIAR ]"};

const int UNIDADES[] = {0, 4096, 8192, 16384, 32768, 65536};
const int NUM_UNIDADES = 6;

// En escritura en bruto los campos 3 a 8 no se usan
bool campoActivo(int i) {
    if (i >= 3 && i <= 8) return config.modo == MODO_ISO;
    return true;
}

std::string siNo(bool b) { return b ? "si" : "no"; }

std::string valorCampo(int i) {
    if (!campoActivo(i)) return "-- no aplica en escritura en bruto --";
    switch (i) {
    case 0:
        if (!config.hayDisp) return "(ninguno)";
        return config.disp.ruta + "  " + textoTamano(config.disp.tamano) + "  " + config.disp.modelo;
    case 1: return config.hayImg ? config.img.nombre : "(ninguna)";
    case 2: return config.modo == MODO_RAW ? "Escritura en bruto (RAW)" : "Preparar desde ISO";
    case 3: return config.particion == PART_MBR ? "MBR" : "GPT";
    case 4: return config.destino == DEST_BIOS ? "BIOS" : "UEFI";
    case 5: return config.fs == FS_FAT32 ? "FAT32" : "NTFS";
    case 6: return config.etiqueta;
    case 7: return config.unidad == 0 ? "Por defecto" : std::to_string(config.unidad / 1024) + " KB";
    case 8: return config.rapido ? "Rapido" : "Completo";
    }
    return "";
}

// Lee un texto escrito por el usuario en la posicion (fila, col)
std::string leerTexto(int fila, int col) {
    char buf[512] = {0};
    move(fila, col);
    echo();
    curs_set(1);
    getnstr(buf, sizeof(buf) - 1);
    noecho();
    curs_set(0);
    return buf;
}

void elegirDispositivo() {
    std::vector<Dispositivo> lista = listarDispositivos();
    int sel = 0;
    while (true) {
        clear();
        mvprintw(1, 2, "Selecciona la USB  (Enter: elegir | r: actualizar | q: volver)");
        if (lista.empty()) mvprintw(3, 2, "No se encontraron memorias USB. Conecta una y presiona r.");
        for (int i = 0; i < (int)lista.size(); i++) {
            if (i == sel) attron(A_REVERSE);
            mvprintw(3 + i, 2, "%-6s %10s   %-24s serial: %s", lista[i].ruta.c_str(),
                     textoTamano(lista[i].tamano).c_str(), lista[i].modelo.c_str(),
                     lista[i].serial.c_str());
            if (i == sel) attroff(A_REVERSE);
        }
        refresh();

        int t = getch();
        if (t == KEY_UP && sel > 0) sel--;
        else if (t == KEY_DOWN && sel + 1 < (int)lista.size()) sel++;
        else if (t == 'r') { lista = listarDispositivos(); sel = 0; }
        else if (t == 'q') return;
        else if (t == '\n' && !lista.empty()) {
            config.disp = lista[sel];
            config.hayDisp = true;
            return;
        }
    }
}

void elegirImagen() {
    clear();
    mvprintw(1, 2, "Escribe la ruta de la imagen (.iso o .img) y presiona Enter:");
    std::string ruta = leerTexto(3, 2);
    if (ruta.empty()) return;

    Imagen img;
    if (!leerImagen(ruta, img)) {
        mensaje = "No se pudo leer la imagen: " + ruta;
        return;
    }
    config.img = img;
    config.hayImg = true;

    // Ajustar las opciones segun lo que soporta la imagen
    config.modo = (!img.esIso || img.hibrida) ? MODO_RAW : MODO_ISO;
    config.destino = img.arrancaUefi ? DEST_UEFI : DEST_BIOS;
    config.particion = config.destino == DEST_UEFI ? PART_GPT : PART_MBR;
    config.fs = FS_FAT32;
}

// Cambia el valor del campo seleccionado
void cambiarCampo(int i) {
    if (!campoActivo(i)) {
        mensaje = "Esa opcion no aplica en escritura en bruto";
        return;
    }
    switch (i) {
    case 0: elegirDispositivo(); break;
    case 1: elegirImagen(); break;
    case 2: config.modo = config.modo == MODO_RAW ? MODO_ISO : MODO_RAW; break;
    case 3: config.particion = config.particion == PART_MBR ? PART_GPT : PART_MBR; break;
    case 4: config.destino = config.destino == DEST_BIOS ? DEST_UEFI : DEST_BIOS; break;
    case 5: config.fs = config.fs == FS_FAT32 ? FS_NTFS : FS_FAT32; break;
    case 6:
        clear();
        mvprintw(1, 2, "Escribe la etiqueta del volumen:");
        config.etiqueta = leerTexto(3, 2);
        break;
    case 7: {
        int k = 0;
        while (k < NUM_UNIDADES && UNIDADES[k] != config.unidad) k++;
        config.unidad = UNIDADES[(k + 1) % NUM_UNIDADES];
        break;
    }
    case 8: config.rapido = !config.rapido; break;
    }
}

// Muestra el resumen y pide escribir SI
bool confirmar() {
    clear();
    attron(A_BOLD);
    mvprintw(1, 2, "CONFIRMACION");
    attroff(A_BOLD);
    mvprintw(3, 2, "Dispositivo: %s  %s  %s  (serial %s)", config.disp.ruta.c_str(),
             textoTamano(config.disp.tamano).c_str(), config.disp.modelo.c_str(),
             config.disp.serial.c_str());
    mvprintw(4, 2, "Imagen:      %s  (%s)", config.img.ruta.c_str(), textoTamano(config.img.tamano).c_str());
    int fila = 5;
    for (int i = 2; i <= 8; i++) {
        if (!campoActivo(i)) continue;
        mvprintw(fila++, 2, "%-21s %s", nombres[i], valorCampo(i).c_str());
    }

    attron(COLOR_PAIR(2) | A_BOLD);
    mvprintw(fila + 1, 2, "ATENCION: se va a borrar TODO el contenido de %s", config.disp.ruta.c_str());
    attroff(COLOR_PAIR(2) | A_BOLD);
    mvprintw(fila + 3, 2, "Escribe SI para continuar (cualquier otra cosa cancela):");
    return leerTexto(fila + 4, 2) == "SI";
}

void pantallaProgreso() {
    timeout(200);   // getch espera maximo 200 ms para refrescar la pantalla
    while (true) {
        std::string etapa, msg;
        int pct;
        bool exito;
        {
            std::lock_guard<std::mutex> l(progreso.m);
            etapa = progreso.etapa;
            pct = progreso.porcentaje;
            msg = progreso.mensaje;
            exito = progreso.exito;
        }
        bool fin = progreso.terminado;

        clear();
        mvprintw(1, 2, "Preparando %s ...", config.disp.ruta.c_str());
        mvprintw(3, 2, "Etapa: %s", etapa.c_str());
        mvprintw(5, 2, "[");
        for (int i = 0; i < 50; i++) addch(i < pct / 2 ? '#' : '-');
        printw("] %3d%%", pct);

        if (!fin) {
            mvprintw(7, 2, progreso.cancelar ? "Cancelando..." : "Presiona c para cancelar");
        } else {
            attron(COLOR_PAIR(exito ? 1 : 2) | A_BOLD);
            mvprintw(7, 2, "%s", msg.c_str());
            attroff(COLOR_PAIR(exito ? 1 : 2) | A_BOLD);
            mvprintw(9, 2, "Presiona una tecla para volver");
        }
        refresh();

        int t = getch();
        if (!fin && t == 'c') progreso.cancelar = true;
        if (fin && t != ERR) {
            mensaje = msg;
            break;
        }
    }
    timeout(-1);
}

void iniciar() {
    std::string error = validar(config);
    if (!error.empty()) {
        mensaje = "No se puede iniciar: " + error;
        return;
    }
    if (!confirmar()) {
        mensaje = "Operacion cancelada, no se escribio nada";
        return;
    }

    // Reiniciar el progreso
    {
        std::lock_guard<std::mutex> l(progreso.m);
        progreso.etapa = "Iniciando";
        progreso.porcentaje = 0;
        progreso.mensaje = "";
        progreso.exito = false;
    }
    progreso.cancelar = false;
    progreso.terminado = false;

    // El trabajo corre en otro hilo para que la interfaz siga respondiendo
    std::thread hilo([] {
        if (config.modo == MODO_RAW) escribirRaw(config, progreso);
        else prepararIso(config, progreso);
        progreso.terminado = true;
    });
    pantallaProgreso();
    hilo.join();
}

void dibujar(int sel) {
    clear();
    attron(A_BOLD);
    mvprintw(0, 2, "PREPARADOR DE MEDIOS USB BOOTEABLES");
    attroff(A_BOLD);

    for (int i = 0; i < NUM_CAMPOS; i++) {
        if (i == sel) attron(A_REVERSE);
        if (i == NUM_CAMPOS - 1) mvprintw(3 + i, 2, "%s", nombres[i]);
        else mvprintw(2 + i, 2, "%-21s %s", nombres[i], valorCampo(i).c_str());
        if (i == sel) attroff(A_REVERSE);
    }

    // Informacion de la imagen
    if (config.hayImg) {
        Imagen& img = config.img;
        mvprintw(14, 2, "Imagen: %s  |  Tamano: %s", img.nombre.c_str(), textoTamano(img.tamano).c_str());
        mvprintw(15, 2, "ISO: %s  Hibrida: %s  BIOS: %s  UEFI: %s  Archivos de 4 GB o mas: %s",
                 siNo(img.esIso).c_str(), siNo(img.hibrida).c_str(), siNo(img.arrancaBios).c_str(),
                 siNo(img.arrancaUefi).c_str(), siNo(img.archivoGrande).c_str());
    }

    // Estado de la configuracion
    std::string error = validar(config);
    if (error.empty()) {
        attron(COLOR_PAIR(1));
        mvprintw(17, 2, "Configuracion valida, puedes iniciar");
        attroff(COLOR_PAIR(1));
    } else {
        attron(COLOR_PAIR(2));
        mvprintw(17, 2, "No se puede iniciar: %s", error.c_str());
        attroff(COLOR_PAIR(2));
    }

    if (!mensaje.empty()) {
        attron(COLOR_PAIR(3));
        mvprintw(19, 2, "%s", mensaje.c_str());
        attroff(COLOR_PAIR(3));
    }
    if (geteuid() != 0) {
        attron(COLOR_PAIR(2));
        mvprintw(20, 2, "Aviso: no eres root, ejecuta con sudo para poder escribir en la USB");
        attroff(COLOR_PAIR(2));
    }

    mvprintw(LINES - 1, 2, "Flechas: mover | Enter: cambiar | q: salir");
    refresh();
}

int main() {
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    if (has_colors()) {
        start_color();
        init_pair(1, COLOR_GREEN, COLOR_BLACK);
        init_pair(2, COLOR_RED, COLOR_BLACK);
        init_pair(3, COLOR_YELLOW, COLOR_BLACK);
    }

    int sel = 0;
    while (true) {
        dibujar(sel);
        int t = getch();
        if (t == 'q') break;
        if (t == KEY_UP && sel > 0) sel--;
        else if (t == KEY_DOWN && sel < NUM_CAMPOS - 1) sel++;
        else if (t == '\n' || t == ' ') {
            mensaje = "";
            if (sel == NUM_CAMPOS - 1) iniciar();
            else cambiarCampo(sel);
        }
    }
    endwin();
    return 0;
}
