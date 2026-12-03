// En sortie filtre passe bas R = 47 kOhms, C = 10 microF

#include "HX711.h"

HX711 capteur;
const int DAT = 3;
const int CLK = 2;

const float FACTEUR = 451.4;     // <-- remplacer par la valeur trouvée à l'étalonnage
const float MASSE_MAX = 5000.0;   // grammes correspondant à PWM = 255 (pleine échelle)

const int pinPWM = 9;             // PWM vers filtre RC puis A0 de l'autre Arduino

float masse;                      // en grammes

void setup() {
  Serial.begin(9600);
  capteur.begin(DAT, CLK);
  capteur.set_scale(FACTEUR);

  delay(1000);                    // laisser le montage se stabiliser
  capteur.tare(20);               // zéro automatique à l'allumage (ne rien toucher !)
}

void loop() {
  masse = capteur.get_units(3);   // grammes, zéro et facteur déjà appliqués

  // Conversion 0…MASSE_MAX g -> PWM 0…255
  int sortiePWM = (int)(masse * 255.0 / MASSE_MAX + 0.5);   // arrondi
  sortiePWM = constrain(sortiePWM, 0, 255);
  analogWrite(pinPWM, sortiePWM);

  Serial.println(masse, 1);
//  Serial.print(F(" g  PWM="));
//  Serial.println(sortiePWM);

  delay(20);
}
