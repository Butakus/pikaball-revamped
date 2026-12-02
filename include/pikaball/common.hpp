#ifndef PIKA_COMMON_HPP
#define PIKA_COMMON_HPP

#include <cstdint>

namespace pika {

// Screen dimensions
// TODO: Take this from config file?
static constexpr int screen_width = 432;
static constexpr int screen_height = 304;
static constexpr int screen_h_width = screen_width / 2;
static constexpr int screen_h_height = screen_height / 2;
static constexpr char window_name [] = "PikaBall MLP Revamped";

static constexpr std::uint64_t ns_per_second = 1000000000;


// Options menu strings
// TODO: Localization?
namespace txt {

static constexpr char str_options [] = "Opciones";
static constexpr char str_opt_music [] = "Musica";
static constexpr char str_opt_speed [] = "Velocidad";
static constexpr char str_opt_points [] = "Puntos";
static constexpr char str_on [] = "ON";
static constexpr char str_off [] = "OFF";
static constexpr char str_slow [] = "Lento";
static constexpr char str_medium [] = "Medio";
static constexpr char str_fast [] = "Rapido";
static constexpr char str_5_pts [] = "5";
static constexpr char str_10_pts [] = "10";
static constexpr char str_15_pts [] = "15";
static constexpr char str_opt_leave [] = "Salir";

// Network game messages
static constexpr char str_net_waiting [] = "Esperando a otro jugador";
static constexpr char str_net_address [] = "Direccion";
static constexpr char str_net_port [] = "Puerto UDP";
static constexpr char str_net_connecting [] = "Conectando con";
static constexpr char str_net_peer_left [] = "El otro jugador se ha ido";
static constexpr char str_net_connection_lost [] = "Se ha perdido la conexion";
static constexpr char str_net_rematch [] = "Enter: revancha";
static constexpr char str_net_rematch_waiting [] = "Esperando al rival";
static constexpr char str_net_peer_wants_rematch [] = "El rival pide revancha";
static constexpr char str_net_match_differs [] = "Error de sincronizacion";
static constexpr char str_net_options [] = "Esc: opciones";
static constexpr char str_net_leave [] = "Esc: salir";
// Network menu
static constexpr char str_net_menu [] = "En red";
static constexpr char str_net_role [] = "Partida";
static constexpr char str_net_host [] = "Crear";
static constexpr char str_net_join [] = "Unirse";
static constexpr char str_net_side [] = "Lado";
static constexpr char str_net_left [] = "Izquierda";
static constexpr char str_net_right [] = "Derecha";
static constexpr char str_net_start [] = "Empezar";
static constexpr char str_net_bad_address [] = "Direccion no valida";
static constexpr char str_net_host_failed [] = "No se pudo crear";
static constexpr char str_net_join_failed [] = "No se pudo conectar";
static constexpr char str_net_back [] = "Enter: volver";


} // namespace pika::txt

} // namespace pika

#endif // PIKA_COMMON_HPP
