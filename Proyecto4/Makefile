# Compila el preparador de USB

CXX = g++
CXXFLAGS = -std=c++17 -Wall -Iinclude -pthread

FUENTES = src/main.cpp src/Dispositivos.cpp src/Imagen.cpp \
          src/Validacion.cpp src/Raw.cpp src/Iso.cpp

preparador: $(FUENTES) include/Config.hpp
	$(CXX) $(CXXFLAGS) $(FUENTES) -o preparador -lncurses

clean:
	rm -f preparador
