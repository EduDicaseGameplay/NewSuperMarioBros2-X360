#pragma once
// O "ar" da comunicacao sem fio local (nwm::UDS, hle/uds.cpp): por onde os quadros passariam entre dois consoles.
// Portado da interface de runtime/src/net/air.h do Clockwork (MIT, (c) 2026 watchmakerers).
// Teste 22 (NSMB2-27): ainda sem rede. air_start devolve false e ninguem aparece por perto: o jogo hospeda e espera
// o segundo jogador, ou procura e nao acha ninguem, sem travar. A rede entre dois consoles entra aqui depois.
#include "../core/base.h"
#include <vector>

namespace net {

// entra no "ar"; false se nao ha rede (o caso de agora)
bool air_start();
// manda um quadro para todos os outros
void air_send(const void *data, size_t size);
// o proximo quadro de outro console, sem esperar; false se nao chegou nenhum
bool air_recv(std::vector<uint8_t> &frame);

}  // namespace net
