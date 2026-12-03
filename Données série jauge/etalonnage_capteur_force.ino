#include "HX711.h"

HX711 capteur;
const int DAT = 3;
const int CLK = 2;

const float MASSE_REF = 100.0;   // masse de référence en grammes

void setup() {
  Serial.begin(9600);
  capteur.begin(DAT, CLK);
  capteur.set_scale();           // facteur = 1 (valeurs brutes)

  Serial.println(F("=== ETALONNAGE CAPTEUR DE FORCE ==="));
  Serial.println(F("1) Capteur au repos, sans charge (monter le dispositif comme en utilisation)."));
  Serial.println(F("   Envoyer 't' pour faire le zero."));
}

void loop() {
  if (!Serial.available()) return;
  char c = Serial.read();

  if (c == 't') {
    capteur.tare(30);            // moyenne de 30 mesures
    Serial.println(F("Zero fait."));
    Serial.println(F("2) Accrocher la masse de 100 g dans le sens de la mesure, attendre que ca se stabilise,"));
    Serial.println(F("   puis envoyer 'c'."));
  }

  if (c == 'c') {
    delay(1000);
    float brut = capteur.get_value(30);   // moyenne - offset (tare)
    float facteur = brut / MASSE_REF;     // unités brutes par gramme

    Serial.print(F("Valeur brute pour "));
    Serial.print(MASSE_REF);
    Serial.print(F(" g : "));
    Serial.println(brut);
    Serial.print(F("FACTEUR = "));
    Serial.println(facteur, 4);
    Serial.println(F("-> Recopier ce facteur dans le sketch principal."));
    Serial.println(F("3) Verification : le poids s'affiche ci-dessous (envoyer 't' pour recommencer)."));

    capteur.set_scale(facteur);
    while (true) {
      Serial.print(capteur.get_units(10), 1);
      Serial.println(F(" g"));
      if (Serial.available() && Serial.read() == 't') break;
      delay(300);
    }
    capteur.set_scale();
    capteur.tare(30);
    Serial.println(F("Zero refait. Envoyer 'c' avec la masse pour recommencer."));
  }
}
