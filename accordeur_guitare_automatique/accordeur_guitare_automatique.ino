/*
  Accordeur de guitare automatique
  Arduino UNO + shield LCD DFR0009 + micro MAX9814 + moteur pas à pas (28BYJ-48 ou NEMA 17)

  Principe : mesure de la période par comparaison du signal avec lui-même décalé
  (différence quadratique, façon YIN/autocorrélation), uniquement autour de la
  note visée. Pas de FFT : insensible aux harmoniques, pas d'erreur d'octave.

  Branchements :
    Micro MAX9814  OUT -> A1, VDD -> 5V, GND -> GND   (A0 est occupée par les boutons du shield)
    MAX9814 GAIN -> GND (40 dB), A/R -> GND (rapport attaque/relâche 1:2000)
    Driver         IN1..IN4 -> D2, D3, D11, D12   (voir DRIVER_ULN2003 plus bas)
    D4..D10 : réservées au shield LCD (D10 = rétro-éclairage)

  Boutons : GAUCHE/DROITE = corde, SELECT = mode auto on/off,
            HAUT/BAS = pas du moteur à la main (test du sens et du couple).
*/
#include <LiquidCrystal.h>
#include <Stepper.h>
#include <EEPROM.h>

// ---------- Brochage ----------
LiquidCrystal lcd(8, 9, 4, 5, 6, 7);
// Choix du moteur :
//   MOTEUR_NEMA17 = 1 : NEMA 17 (42BYGHW811), ou mieux le NEMA 23 qui va moins peiner pour tendre la corde
//        DRIVER_A4988 = 1 : driver A4988 / DRV8825 pilotés par STEP/DIR   <- recommandé
//             DIR -> D2, STEP -> D3. Montage minimal validé : rien sur ENABLE ni sur les broches de micro-pas
//             (pas entier, 200 pas/tour). Options plus bas : UTILISER_ENABLE et MICROPAS_1_8.
//        DRIVER_A4988 = 0 : L298N en demi-pas (400 pas/tour)
//             !! 27 ohms / 10 W en série sur un fil de CHAQUE bobine, sinon tout grille
//   MOTEUR_NEMA17 = 0 : petit moteur à réducteur (28BYJ-48 ...) avec la bibliothèque Stepper :
//        DRIVER_ULN2003 = 1 : carte ULN2003 (ordre IN1, IN3, IN2, IN4)
//        DRIVER_ULN2003 = 0 : module L298N  (ordre IN1, IN2, IN3, IN4)
#define MOTEUR_NEMA17 1
#define DRIVER_A4988 1
#define DRIVER_ULN2003 1
#if MOTEUR_NEMA17
#if DRIVER_A4988
#define UTILISER_ENABLE 1                           // 1 : ENABLE relié à D11 pour couper le courant entre deux corrections
#define MICROPAS_1_8    1                           // 1 : M0 et M1 au 5 V, M2 à GND (1600 pas/tour, plus fin et plus doux)
const uint8_t PIN_DIR  = 2;
const uint8_t PIN_STEP = 3;
const uint8_t PIN_EN   = 11;                        // actif à l'état bas (utilisé si UTILISER_ENABLE = 1)
const unsigned int FACTEUR_MONTEE = 5;              // quand il faut tendre la corde : pas 5 fois plus lents (= beaucoup plus de couple) pour le NEMA 17, mettre à 1 pour le NEMA 23
#if MICROPAS_1_8
const float STEPS_TOUR = 1600.0;                    // 200 pas x 8
const unsigned int DELAI_MAX_US = 2500;             // période d'un pas au départ (lent)...
const unsigned int DELAI_MIN_US = 1000;             // ...puis en vitesse de croisière
const unsigned int RAMPE_PAS    = 80;               // nombre de pas pour accélérer
#else
const float STEPS_TOUR = 200.0;                     // pas entier (comme le montage de test)
const unsigned int DELAI_MAX_US = 4000;
const unsigned int DELAI_MIN_US = 2000;             // 2 ms/pas = 150 tr/min
const unsigned int RAMPE_PAS    = 10;
#endif
#else
const float STEPS_TOUR = 400.0;                     // demi-pas : 200 pas x 2
#endif
#else
const float STEPS_TOUR = 2048.0;                    // 28BYJ-48 avec réducteur
#if DRIVER_ULN2003
Stepper moteur(2048, 2, 11, 3, 12);
#else
Stepper moteur(2048, 2, 3, 11, 12);
#endif
#endif
const float ECHELLE = STEPS_TOUR / 2048.0;          // ramène tous les réglages en pas à l'échelle du moteur
const uint8_t PINS_MOTEUR[4] = {2, 3, 11, 12};      // IN1..IN4 du driver

const int     RPM = 5;                              // petit moteur à réducteur : 3 à 6 tr/min (couple)
const int     DELAI_PAS_MS = 5;                     // NEMA 17 : 5 ms par demi-pas (~30 tr/min)
const uint8_t PIN_MIC = 1;                          // A1

// ---------- Réglages ----------
const float    FS = 16000000.0 / 128.0 / 13.0;      // 9615,4 Hz (ADC en free-running)
const uint16_t N = 400;                             // échantillons par capture (~41 ms)
const int      SEUIL_PINCE = 25;                    // déclenchement (sur 1023) : à ajuster
const int      AMP_MIN = 30;                        // amplitude crête-crête minimale
const float    QUALITE_MAX = 0.30;                  // 0 = parfaitement périodique, 1 = bruit
const float    PLAGE = 0.10;                        // recherche à +/-10 % autour de la note (~ +/-1,7 demi-ton)
const float    TOLERANCE_CENTS = 4.0;
const float    RATIO_MECA = 1.0;                    // démultiplication ajoutée entre moteur et cheville (ex. 3.0 pour des engrenages 3:1)
const long     PAS_MAX = (long)(400 * RATIO_MECA * ECHELLE);  // sécurité : pas max par correction (~80 cents)
const float    CENTS_K = 1731.2340;                 // 1200 / ln(2)

const char* const NOM[6]  = {"E2", "A2", "D3", "G3", "B3", "E4"};
const float       FREQ[6] = {82.41, 110.00, 146.83, 196.00, 246.94, 329.63};

// ---------- État ----------
int     centreADC = 256;                            // niveau de repos du MAX9814 (1,25 V), recalé au démarrage
int16_t buf[N];
uint8_t corde = 5;                                   // 0=E2 1=A2 2=D3 3=G3 4=B3 5=E4 : on démarre par le Mi aigu
bool    modeAuto = true;                            // démarrage directement en mode automatique
const int8_t SENS_INITIAL = +1;                     // sens par défaut (inverse-le si la corde part à l'envers au 1er essai)
int8_t  sens = SENS_INITIAL;                        // +1 : pas positifs = on monte ; appris et mémorisé en EEPROM
bool    sensVerifie = false;                        // vrai quand un mouvement a confirmé le sens
#define PAS_PAR_CENT_INIT (5 * RATIO_MECA * ECHELLE)
float   pasParCent[6] = {PAS_PAR_CENT_INIT, PAS_PAR_CENT_INIT, PAS_PAR_CENT_INIT, PAS_PAR_CENT_INIT, PAS_PAR_CENT_INIT, PAS_PAR_CENT_INIT};  // estimation initiale, s'affine toute seule
long    dernierPas = 0;
float   derniereErr = 0;

enum {B_AUCUN, B_DROITE, B_HAUT, B_BAS, B_GAUCHE, B_SELECT};

uint8_t lireBouton() {
  analogRead(A0);                                   // 1re lecture jetée (l'ADC vient de lire le micro)
  int v = analogRead(A0);
  if (v < 50)  return B_DROITE;
  if (v < 250) return B_HAUT;
  if (v < 450) return B_BAS;
  if (v < 650) return B_GAUCHE;
  if (v < 850) return B_SELECT;
  return B_AUCUN;
}

// ---------- Moteur ----------
void relacher() {                                   // coupe le courant : pas de chauffe, la vis sans fin tient la corde
#if MOTEUR_NEMA17 && DRIVER_A4988
#if UTILISER_ENABLE
  digitalWrite(PIN_EN, HIGH);                       // driver désactivé : plus de courant dans les bobines
#endif
#else
  for (uint8_t i = 0; i < 4; i++) digitalWrite(PINS_MOTEUR[i], LOW);
#endif
}

#if MOTEUR_NEMA17 && DRIVER_A4988
void tourner(long pas) {                            // pas > 0 : on veut monter en fréquence
  bool monter = (pas > 0);                          // tendre la corde demande plus de couple : on y va plus lentement
  pas *= sens;
  digitalWrite(PIN_DIR, pas > 0 ? HIGH : LOW);
  long n = labs(pas);
#if UTILISER_ENABLE
  digitalWrite(PIN_EN, LOW);                        // active le driver
  delay(2);
#endif
  delayMicroseconds(100);                           // temps de prise en compte de DIR
  for (long i = 0; i < n; i++) {
    long k = (i < (long)RAMPE_PAS) ? i : (long)RAMPE_PAS;
    unsigned int d = DELAI_MAX_US - (unsigned long)(DELAI_MAX_US - DELAI_MIN_US) * k / RAMPE_PAS;
    if (monter) d *= FACTEUR_MONTEE;
    digitalWrite(PIN_STEP, HIGH);                   // signal carré : moitié haut, moitié bas
    delayMicroseconds(d / 2);
    digitalWrite(PIN_STEP, LOW);
    delayMicroseconds(d / 2);
  }
  delay(2);
  relacher();
}
#elif MOTEUR_NEMA17
// Demi-pas bipolaire, bit0 = IN1, bit1 = IN2, bit2 = IN3, bit3 = IN4
const uint8_t DEMI_PAS[8] = {0b0101, 0b0100, 0b0110, 0b0010, 0b1010, 0b1000, 0b1001, 0b0001};
int8_t phase = 0;

void tourner(long pas) {                            // pas > 0 : on veut monter en fréquence
  pas *= sens;
  bool avant = (pas > 0);
  long n = labs(pas);
  for (long i = 0; i < n; i++) {
    phase = (phase + (avant ? 1 : 7)) & 7;
    uint8_t v = DEMI_PAS[phase];
    for (uint8_t b = 0; b < 4; b++) digitalWrite(PINS_MOTEUR[b], (v >> b) & 1);
    delay(DELAI_PAS_MS);
  }
  relacher();
}
#else
void tourner(long pas) {                            // pas > 0 : on veut monter en fréquence
  moteur.step(pas * sens);
  relacher();
}
#endif

// ---------- Acquisition : ADC en free-running, cadence exacte ----------
void capture() {
  ADMUX  = _BV(REFS0) | PIN_MIC;                    // référence AVcc, entrée A1, 10 bits
  ADCSRB = 0;                                       // free-running
  ADCSRA = _BV(ADEN) | _BV(ADSC) | _BV(ADATE) | _BV(ADPS2) | _BV(ADPS1) | _BV(ADPS0);  // /128
  while (!(ADCSRA & _BV(ADIF)));                    // 1re conversion jetée
  ADCSRA |= _BV(ADIF);
  for (uint16_t i = 0; i < N; i++) {
    while (!(ADCSRA & _BV(ADIF)));
    ADCSRA |= _BV(ADIF);
    buf[i] = ADC;
  }
  ADCSRA &= ~_BV(ADATE);                            // retour au mode normal pour analogRead()
  while (ADCSRA & _BV(ADSC));
}

// ---------- Mesure de fréquence : renvoie 0 si échec ----------
float mesurerFrequence(float fCible, float &qualite) {
  long s = 0;
  for (uint16_t i = 0; i < N; i++) s += buf[i];
  int16_t moy = s / (long)N;
  int16_t pmin = 32767, pmax = -32768;
  for (uint16_t i = 0; i < N; i++) {
    buf[i] -= moy;
    if (buf[i] < pmin) pmin = buf[i];
    if (buf[i] > pmax) pmax = buf[i];
  }
  qualite = 1;
  if (pmax - pmin < AMP_MIN) return 0;

  // Décalage testé = k périodes (k choisi pour avoir ~120 échantillons de décalage
  // => meilleure résolution sur les cordes aiguës)
  float P0 = FS / fCible;
  int k = (int)(120.0 / P0 + 0.5);
  if (k < 1) k = 1;
  int lagMin = (int)(k * P0 * (1.0 - PLAGE));
  int lagMax = (int)(k * P0 * (1.0 + PLAGE)) + 1;
  int n = lagMax - lagMin + 1;
  if (n < 3 || n > 40) return 0;
  uint16_t M = N - lagMax - 1;                      // même nombre d'échantillons comparés pour tous les décalages

  static uint32_t D[40];
  uint32_t dmin = 0xFFFFFFFF;
  int imin = 0;
  for (int j = 0; j < n; j++) {
    int t = lagMin + j;
    uint32_t d = 0;
    for (uint16_t i = 0; i < M; i++) {
      int32_t e = (int32_t)buf[i] - buf[i + t];
      d += e * e;
    }
    D[j] = d;
    if (d < dmin) { dmin = d; imin = j; }
  }

  uint32_t E = 0;
  for (uint16_t i = 0; i < M; i++) E += (int32_t)buf[i] * buf[i];
  qualite = (float)dmin / (2.0 * E + 1.0);
  if (qualite > QUALITE_MAX) return 0;
  if (imin == 0 || imin == n - 1) return 0;         // minimum au bord : note hors plage

  // Interpolation parabolique autour du minimum (précision < 1/10 d'échantillon)
  float dm = D[imin - 1], d0 = D[imin], dp = D[imin + 1];
  float den = dm - 2.0 * d0 + dp;
  float delta = (den > 0) ? 0.5 * (dm - dp) / den : 0;
  float tau = lagMin + imin + delta;
  return k * FS / tau;
}

// ---------- Affichage ----------
const char* actionAff = "";                         // SERRE / LACHE / OK : ce que fait le moteur pour la mesure affichée
void afficher(float f, float cents) {
  lcd.setCursor(0, 0);
  lcd.print(NOM[corde]); lcd.print(' '); lcd.print(FREQ[corde], 1);
  lcd.print(F("Hz "));
  if (modeAuto && actionAff[0]) { lcd.print(actionAff); lcd.print(F("      ")); }
  else lcd.print(modeAuto ? F("AUTO   ") : F("MANU   "));
  lcd.setCursor(0, 1);
  if (f <= 0) {
    lcd.print(F("pincez la corde "));
  } else if (fabs(cents) <= TOLERANCE_CENTS) {
    lcd.print(f, 1); lcd.print(F("Hz  OK       "));
  } else {
    lcd.print(f, 1); lcd.print(F("Hz "));
    if (cents > 0) lcd.print('+');
    lcd.print(cents, 0); lcd.print(F("c      "));
  }
}

// ---------- Mémorisation du sens ----------
void sauverSens() {
  EEPROM.update(0, 0x42);
  EEPROM.update(1, (uint8_t)sens);
}

// ---------- Boutons : anti-rebond, appui long toujours pris en compte ----------
// Un appui est validé quand le même bouton est lu pendant 40 ms, et traité UNE fois.
// Si la boucle était occupée (moteur, mesure), l'appui maintenu est pris dès qu'elle revient.
uint8_t evenementBouton() {
  static uint8_t vu = B_AUCUN;
  static unsigned long depuis = 0;
  static bool traite = false;
  uint8_t b = lireBouton();
  unsigned long t = millis();
  if (b != vu) { vu = b; depuis = t; return B_AUCUN; }
  if (b == B_AUCUN) { if (t - depuis >= 80) traite = false; return B_AUCUN; }
  if (!traite && t - depuis >= 40) { traite = true; return b; }
  return B_AUCUN;
}

void actionBouton(uint8_t b) {
  Serial.print("bouton "); Serial.println(b);
  if (b == B_DROITE) { corde = (corde + 5) % 6; dernierPas = 0; actionAff = ""; afficher(0, 0); }   // corde suivante (E4 > B3 > G3 > D3 > A2 > E2)
  if (b == B_GAUCHE) { corde = (corde + 1) % 6; dernierPas = 0; actionAff = ""; afficher(0, 0); }   // corde précédente
  if (b == B_SELECT) { modeAuto = !modeAuto;    dernierPas = 0; actionAff = ""; afficher(0, 0); }
  if (b == B_HAUT)   tourner((long)(200 * RATIO_MECA * ECHELLE));                // test manuel du moteur
  if (b == B_BAS)    tourner(-(long)(200 * RATIO_MECA * ECHELLE));
}

// Attente qui continue de surveiller les boutons (remplace delay())
void attendre(unsigned long ms) {
  unsigned long t0 = millis();
  while (millis() - t0 < ms) {
    uint8_t b = evenementBouton();
    if (b != B_AUCUN) actionBouton(b);
    delay(2);
  }
}

// ---------- Correction : le moteur réagit à la mesure AFFICHÉE ----------
// cents < 0 (trop bas)  -> SERRE  de |cents| x pas/cent x 0,8
// cents > 0 (trop haut) -> LACHE  de |cents| x pas/cent x 0,8
bool corriger(float f, float cents) {               // renvoie vrai si la corde est accordée
  if (fabs(cents) <= TOLERANCE_CENTS) { dernierPas = 0; actionAff = "OK"; afficher(f, cents); return true; }

  // Apprentissage prudent du pas/cent (jamais du sens) : seulement si le mouvement précédent
  // a donné une variation nette dans le bon sens, avec des bornes pour éviter toute dérive
  if (dernierPas != 0) {
    float delta = cents - derniereErr;
    float voulu = (dernierPas > 0) ? 1 : -1;
    if (labs(dernierPas) >= 5 && fabs(delta) > 8 && delta * voulu > 0) {
      float est = fabs((float)dernierPas) / fabs(delta);
      est = constrain(est, 0.4 * PAS_PAR_CENT_INIT, 2.5 * PAS_PAR_CENT_INIT);
      pasParCent[corde] = 0.7 * pasParCent[corde] + 0.3 * est;
    }
  }

  float aRattraper = -cents;                        // > 0 : il faut monter (serrer)
  long pas = lround(aRattraper * pasParCent[corde] * 0.8);
  if (pas == 0) pas = (aRattraper > 0) ? 1 : -1;    // jamais "pas de réaction" si l'écart dépasse la tolérance
  pas = constrain(pas, -PAS_MAX, PAS_MAX);

  actionAff = (pas > 0) ? "SERRE" : "LACHE";
  afficher(f, cents);                               // l'écran montre la mesure ET l'action avant que le moteur tourne
  Serial.print("action "); Serial.print(actionAff); Serial.print(" pas="); Serial.println(pas);

  derniereErr = cents;
  dernierPas = pas;
  tourner(pas);
  attendre(500);                                    // laisse les vibrations du moteur retomber (boutons surveillés)
  return false;
}

// Corde accordée : on passe à la suivante (Mi aigu > Si > Sol > Ré > La > Mi grave)
void cordeSuivante() {
  attendre(1500);                                   // le temps de lire OK
  dernierPas = 0;
  actionAff = "";
  if (corde == 0) {                                 // Mi grave terminé : toute la guitare est accordée
    lcd.setCursor(0, 0); lcd.print(F("GUITARE ACCORDEE"));
    lcd.setCursor(0, 1); lcd.print(F("Select = refaire "));
    modeAuto = false;
    corde = 5;
    attendre(4000);
  } else {
    corde--;
  }
  afficher(0, 0);
}

void setup() {
  Serial.begin(115200);
  lcd.begin(16, 2);
#if MOTEUR_NEMA17 && DRIVER_A4988
  pinMode(PIN_DIR, OUTPUT);
  pinMode(PIN_STEP, OUTPUT);
#if UTILISER_ENABLE
  pinMode(PIN_EN, OUTPUT);
  digitalWrite(PIN_EN, HIGH);                       // moteur coupé au démarrage
#endif
#elif MOTEUR_NEMA17
  for (uint8_t i = 0; i < 4; i++) pinMode(PINS_MOTEUR[i], OUTPUT);
#else
  moteur.setSpeed(RPM);
#endif
  if (false && EEPROM.read(0) == 0x42) {            // désactivé : le sens est fixé par SENS_INITIAL (pas d'état caché)
    int8_t m = (int8_t)EEPROM.read(1);
    if (m == 1 || m == -1) { sens = m; sensVerifie = true; }
  }
  relacher();

  // Niveau de repos réel du micro (dépend de la tension d'alimentation : ~256 sous 5 V)
  delay(500);                                       // laisse le MAX9814 se stabiliser
  long somme = 0;
  for (uint8_t i = 0; i < 64; i++) { somme += analogRead(PIN_MIC); delay(5); }
  centreADC = somme / 64;
  Serial.print("centre ADC = "); Serial.println(centreADC);

  afficher(0, 0);
}

void loop() {
  uint8_t b = evenementBouton();
  if (b != B_AUCUN) actionBouton(b);

  // Détection d'un pincement
  if (abs(analogRead(PIN_MIC) - centreADC) > SEUIL_PINCE) {
    delay(150);                                     // on saute l'attaque (sons inharmoniques)
    capture();
    float q;
    float f = mesurerFrequence(FREQ[corde], q);
    float cents = (f > 0) ? CENTS_K * log(f / FREQ[corde]) : 0;

    Serial.print(f, 2); Serial.print(" Hz  "); Serial.print(cents, 1);
    Serial.print(" c  q="); Serial.println(q, 3);

    actionAff = "";
    afficher(f, cents);
    if (f > 0 && modeAuto) {
      if (corriger(f, cents)) cordeSuivante();      // accordée : on passe à la corde suivante
    }
    attendre(600);
  }
}
