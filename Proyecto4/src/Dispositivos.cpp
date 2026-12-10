// Lista las memorias USB usando lsblk, las vuelve a comprobar y las desmonta

#include <cstdio>
#include <cstdlib>
#include <sstream>

#include "Config.hpp"

// Ejecuta un comando y devuelve lo que imprime
std::string ejecutar(const std::string& comando) {
    std::string salida;
    FILE* f = popen(comando.c_str(), "r");
    if (!f) return salida;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) salida += buf;
    pclose(f);
    return salida;
}

// Quita espacios al final
static std::string recortar(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.pop_back();
    return s;
}

// Saca el valor de CLAVE="valor" de una linea de lsblk -P
static std::string valor(const std::string& linea, const std::string& clave) {
    std::string buscar = clave + "=\"";
    size_t ini = linea.find(buscar);
    if (ini == std::string::npos) return "";
    ini += buscar.size();
    size_t fin = linea.find('"', ini);
    return recortar(linea.substr(ini, fin - ini));
}

// Revisa si el disco tiene montado el sistema (/, /boot o swap)
static bool esDelSistema(const std::string& ruta) {
    std::istringstream salida(ejecutar("lsblk -n -l -o MOUNTPOINT " + ruta));
    std::string m;
    while (getline(salida, m)) {
        m = recortar(m);
        if (m == "/" || m.rfind("/boot", 0) == 0 || m == "[SWAP]") return true;
    }
    return false;
}

std::vector<Dispositivo> listarDispositivos() {
    std::vector<Dispositivo> lista;
    std::istringstream salida(ejecutar("lsblk -d -b -n -P -o NAME,SIZE,TYPE,TRAN,MODEL,SERIAL"));
    std::string linea;
    while (getline(salida, linea)) {
        Dispositivo d;
        d.nombre = valor(linea, "NAME");
        d.ruta = "/dev/" + d.nombre;
        d.tamano = atoll(valor(linea, "SIZE").c_str());
        d.modelo = valor(linea, "MODEL");
        d.serial = valor(linea, "SERIAL");

        // USB de prueba: un archivo usb_prueba.img conectado con losetup
        // (sirve para probar en WSL o una PC sin memoria USB)
        std::string archivo = recortar(ejecutar("cat /sys/block/" + d.nombre + "/loop/backing_file 2>/dev/null"));
        bool dePrueba = valor(linea, "TYPE") == "loop" && archivo.size() >= 14 &&
                        archivo.compare(archivo.size() - 14, 14, "usb_prueba.img") == 0;
        if (dePrueba) {
            d.modelo = "USB de prueba";
            d.serial = archivo;
        }

        // solo discos conectados por USB (o la USB de prueba)
        bool esUsb = valor(linea, "TYPE") == "disk" && valor(linea, "TRAN") == "usb";
        if (!esUsb && !dePrueba) continue;

        if (d.tamano == 0) continue;                          // lector sin memoria
        if (d.modelo.empty() && d.serial.empty()) continue;  // no se puede identificar
        if (esDelSistema(d.ruta)) continue;                  // nunca el disco del sistema
        lista.push_back(d);
    }
    return lista;
}

// Antes de escribir se comprueba que la USB siga siendo la misma
bool verificarDispositivo(const Dispositivo& d) {
    for (const Dispositivo& x : listarDispositivos()) {
        if (x.nombre == d.nombre && x.serial == d.serial &&
            x.modelo == d.modelo && x.tamano == d.tamano) {
            return true;
        }
    }
    return false;
}

// Desmonta todas las particiones montadas de la USB
bool desmontarDispositivo(const Dispositivo& d) {
    std::istringstream salida(ejecutar("lsblk -n -P -o PATH,MOUNTPOINT " + d.ruta));
    std::string linea;
    while (getline(salida, linea)) {
        std::string punto = valor(linea, "MOUNTPOINT");
        if (punto.empty()) continue;
        std::string comando = "umount " + valor(linea, "PATH") + " 2>/dev/null";
        if (system(comando.c_str()) != 0) return false;
    }
    return true;
}
