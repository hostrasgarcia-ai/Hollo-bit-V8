#include "bn_core.h"
#include "bn_keypad.h"
#include "bn_fixed.h"
#include "bn_algorithm.h"
#include "bn_math.h"
#include "bn_vector.h"
#include "bn_optional.h"
#include "bn_sprite_ptr.h"
#include "bn_regular_bg_ptr.h"
#include "bn_sound_items.h"
#include "bn_bg_palettes.h"
#include "bn_sprite_palettes.h"
#include "bn_colors.h"

#include "bn_sprite_items_hero.h"
#include "bn_sprite_items_flowery.h"
#include "bn_sprite_items_orb.h"
#include "bn_sprite_items_knight.h"
#include "bn_sprite_items_hopper.h"
#include "bn_sprite_items_beetle.h"
#include "bn_sprite_items_enemy.h"
#include "bn_sprite_items_flyer.h"
#include "bn_sprite_items_boss.h"
#include "bn_sprite_items_lever.h"
#include "bn_sprite_items_door.h"
#include "bn_sprite_items_spark.h"
#include "bn_sprite_items_slashfx.h"
#include "bn_sprite_items_silk.h"
#include "bn_sprite_items_paused.h"
#include "bn_sprite_items_life.h"
#include "bn_sprite_items_selector.h"
#include "bn_regular_bg_items_menu.h"
#include "bn_regular_bg_items_battle.h"
#include "bn_regular_bg_items_select.h"
#include "bn_regular_bg_items_controls.h"
#include "bn_regular_bg_items_credits.h"
#include "rooms_data.h"

// Cada zona tiene 16 salas (una pantalla de 240x160 cada una):
//   0 a 13  = laberinto con enemigos
//   14      = sala del jefe (no se puede salir hasta vencerlo)
//   15      = sala del puzzle (si te caes, mueres; la puerta pide la palanca del jefe)
// Coordenadas: (0, 0) es el centro de la pantalla; x crece a la derecha, y hacia abajo.
// Los datos de las salas (plataformas, enemigos y salidas) están en rooms_data.h

namespace
{
    constexpr int kind_crawler = 0;   // oruga de musgo: patrulla
    constexpr int kind_flyer = 1;     // volador: persigue a Hornet si se acerca
    constexpr int kind_hopper = 2;    // saltarín (Scuttler): patrulla y da brincos
    constexpr int kind_beetle = 3;    // escarabajo con armadura: lento y aguanta 4 golpes

    constexpr int enemy_count = 4;
    constexpr int final_floor = 56;      // suelo de la batalla final
    constexpr int final_boss_hp = 30;
    constexpr int orb_count = 6;
    constexpr int arena_room = 14;
    constexpr int puzzle_room = 15;

    constexpr int exit_x = 116;          // al pasar este límite se cambia de sala
    constexpr int fall_y = 100;          // al caer por debajo de esta altura se cae a otra sala
    constexpr int feet_offset = 30;      // del centro del sprite de Hornet a sus pies
    constexpr int enemy_center_offset = 16;
    constexpr int edge_limit = 120;

    constexpr bn::fixed gravity = 0.25;
    constexpr bn::fixed jump_speed = -5;
    constexpr bn::fixed pogo_speed = -4.5;
    constexpr bn::fixed move_speed = 1.5;
    constexpr bn::fixed dash_speed = 4;
    constexpr bn::fixed enemy_speed = 0.4;
    constexpr bn::fixed flyer_speed_x = 0.6;
    constexpr bn::fixed flyer_speed_y = 0.4;
    constexpr bn::fixed boss_walk_speed = 0.7;
    constexpr bn::fixed boss_charge_speed = 2.2;

    constexpr int max_lives = 5;
    constexpr int max_silk = 6;
    constexpr int silk_to_heal = 3;
    constexpr int boss_max_hp = 12;
    constexpr int invulnerable_frames = 90;
    constexpr int dash_frames = 10;
    constexpr int dash_cooldown_frames = 50;

    // Cuadros de la hoja de sprites de Hornet
    constexpr int frame_idle = 0;
    constexpr int frame_walk_first = 1;   // 1..4
    constexpr int walk_frames = 4;
    constexpr int frame_jump_up = 5;
    constexpr int frame_jump_mid = 6;
    constexpr int frame_jump_down = 7;
    constexpr int walk_wait = 6;          // updates entre cuadros
    constexpr int frame_attack_first = 8; // 8..11
    constexpr int attack_frames = 4;
    constexpr int attack_wait = 4;        // updates entre cuadros del ataque
    constexpr int frame_dash_first = 12;  // 12..15

    bn::sprite_ptr create_enemy_sprite(const rooms::enemy_data& spawn)
    {
        if(spawn.kind == kind_flyer)
        {
            return bn::sprite_items::flyer.create_sprite(spawn.x, spawn.y);
        }

        if(spawn.kind == kind_hopper)
        {
            return bn::sprite_items::hopper.create_sprite(spawn.x, spawn.y - enemy_center_offset);
        }

        if(spawn.kind == kind_beetle)
        {
            return bn::sprite_items::beetle.create_sprite(spawn.x, spawn.y - enemy_center_offset);
        }

        return bn::sprite_items::enemy.create_sprite(spawn.x, spawn.y - enemy_center_offset);
    }

    struct enemy
    {
        enemy(const rooms::enemy_data& spawn) :
            sprite(create_enemy_sprite(spawn)),
            kind(spawn.kind),
            flying(spawn.kind == kind_flyer),
            x(spawn.x),
            y(spawn.y),
            home_y(spawn.y),
            min_x(spawn.min_x),
            max_x(spawn.max_x),
            hp(spawn.kind == kind_flyer ? 1 : (spawn.kind == kind_beetle ? 4 : 2))
        {
        }

        bn::sprite_ptr sprite;
        int kind;
        bool flying;
        bn::fixed x;
        bn::fixed y;
        int home_y;
        int min_x;
        int max_x;
        int dir = 1;
        int hp;
        int flash = 0;
        bn::fixed knock = 0;
        bn::fixed hop = 0;      // altura del salto (solo saltarines)
        bn::fixed hop_v = 0;
        int last_hit_id = -1;
        bool alive = true;
        int anim = 0;
    };

    bool overlaps(bn::fixed ax1, bn::fixed ax2, bn::fixed ay1, bn::fixed ay2,
                  bn::fixed bx1, bn::fixed bx2, bn::fixed by1, bn::fixed by2)
    {
        return ax1 < bx2 && ax2 > bx1 && ay1 < by2 && ay2 > by1;
    }

    // Fundido a negro de toda la pantalla (0 = normal, 1 = negro)
    void set_screen_fade(bn::fixed intensity)
    {
        bn::bg_palettes::set_fade(bn::colors::black, intensity);
        bn::sprite_palettes::set_fade(bn::colors::black, intensity);
    }
}

int main()
{
    bn::core::init();

    bool knight = false;   // false = Hornet, true = El Caballero

    // Menú principal: arriba/abajo para elegir, A o START para confirmar
    {
        constexpr int option_y[3] = { 16, 32, 48 };   // posición en pantalla de JUGAR, CONTROLES y CREDITOS

        bn::optional<bn::regular_bg_ptr> menu_bg = bn::regular_bg_items::menu.create_bg(0, 0);
        bn::sprite_ptr selector_left = bn::sprite_items::selector.create_sprite(-54, option_y[0]);
        bn::sprite_ptr selector_right = bn::sprite_items::selector.create_sprite(54, option_y[0]);
        selector_right.set_horizontal_flip(true);

        int selected = 0;
        int menu_screen = 0;  // 0 = menú, 1 = controles, 2 = créditos, 3 = elegir personaje
        int choice = 0;
        constexpr int choice_y[2] = { 24, 40 };

        while(true)
        {
            if(menu_screen == 0)
            {
                if(bn::keypad::up_pressed() && selected > 0)
                {
                    --selected;
                }
                else if(bn::keypad::down_pressed() && selected < 2)
                {
                    ++selected;
                }

                selector_left.set_y(option_y[selected]);
                selector_right.set_y(option_y[selected]);

                if(bn::keypad::a_pressed() || bn::keypad::start_pressed())
                {
                    if(selected == 0)
                    {
                        menu_screen = 3;
                        menu_bg.reset();
                        menu_bg = bn::regular_bg_items::select.create_bg(0, 0);
                        selector_left.set_y(choice_y[choice]);
                        selector_right.set_y(choice_y[choice]);
                        bn::core::update();
                        continue;
                    }

                    menu_screen = selected;
                    menu_bg.reset();
                    selector_left.set_visible(false);
                    selector_right.set_visible(false);

                    if(menu_screen == 1)
                    {
                        menu_bg = bn::regular_bg_items::controls.create_bg(0, 0);
                    }
                    else
                    {
                        menu_bg = bn::regular_bg_items::credits.create_bg(0, 0);
                    }
                }
            }
            else if(menu_screen == 3)
            {
                if(bn::keypad::up_pressed() && choice > 0)
                {
                    --choice;
                }
                else if(bn::keypad::down_pressed() && choice < 1)
                {
                    ++choice;
                }

                selector_left.set_y(choice_y[choice]);
                selector_right.set_y(choice_y[choice]);

                if(bn::keypad::a_pressed() || bn::keypad::start_pressed())
                {
                    knight = choice == 1;
                    break;
                }

                if(bn::keypad::b_pressed())
                {
                    menu_screen = 0;
                    menu_bg.reset();
                    menu_bg = bn::regular_bg_items::menu.create_bg(0, 0);
                    selector_left.set_y(option_y[selected]);
                    selector_right.set_y(option_y[selected]);
                }
            }
            else if(bn::keypad::b_pressed() || bn::keypad::a_pressed() || bn::keypad::start_pressed())
            {
                menu_screen = 0;
                menu_bg.reset();
                menu_bg = bn::regular_bg_items::menu.create_bg(0, 0);
                selector_left.set_visible(true);
                selector_right.set_visible(true);
            }

            bn::core::update();
        }
    }

    bn::optional<bn::regular_bg_ptr> bg;
    // La hoja de Hornet mira a la izquierda y la del Caballero a la derecha; empieza mirando a la derecha
    bn::sprite_ptr hero = knight ? bn::sprite_items::knight.create_sprite(0, 0) : bn::sprite_items::hero.create_sprite(0, 0);
    hero.set_horizontal_flip(! knight);

    bn::vector<enemy, enemy_count> enemies;
    bn::vector<bn::sprite_ptr, max_lives> masks;
    bn::vector<bn::sprite_ptr, max_silk> silk_pips;
    bn::vector<bn::sprite_ptr, boss_max_hp> boss_pips;
    bn::vector<bn::sprite_ptr, 4> sparks;
    bn::optional<bn::sprite_ptr> boss_sprite;
    bn::optional<bn::sprite_ptr> lever_sprite;
    bn::optional<bn::sprite_ptr> door_sprite;
    bn::fixed spark_x[4] = { 0, 0, 0, 0 };
    bn::fixed spark_y[4] = { 0, 0, 0, 0 };
    int spark_timer[4] = { 0, 0, 0, 0 };

    for(int i = 0; i < max_lives; ++i)
    {
        masks.push_back(bn::sprite_items::life.create_sprite(-108 + i * 14, -68));
    }

    for(int i = 0; i < max_silk; ++i)
    {
        silk_pips.push_back(bn::sprite_items::silk.create_sprite(-108 + i * 9, -56));
    }

    for(int i = 0; i < 4; ++i)
    {
        sparks.push_back(bn::sprite_items::spark.create_sprite(0, 0));
        sparks[i].set_visible(false);
    }


    bn::sprite_ptr slash_fx = bn::sprite_items::slashfx.create_sprite(0, 0);
    slash_fx.set_visible(false);

    bn::sprite_ptr pause_sprite = bn::sprite_items::paused.create_sprite(0, 0);
    pause_sprite.set_visible(false);

    bn::sprite_ptr lever_hud = bn::sprite_items::lever.create_sprite(-100, -42);
    lever_hud.set_visible(false);

    // Progreso de cada zona
    bool boss_defeated[rooms::zone_count] = {};
    bool door_open[rooms::zone_count] = {};
    int lever_state[rooms::zone_count] = {};       // 0 = no hay, 1 = en el suelo, 2 = la llevas, 3 = usada
    int lever_x[rooms::zone_count] = {};

    int zone = 0;
    int room_index = 0;
    int lives = max_lives;
    int silk = 0;
    int invulnerable = 0;
    bn::fixed x = -200;
    bn::fixed feet_y = 0;
    bn::fixed vy = 0;
    bool on_ground = true;
    bool facing_right = true;
    int jumps_left = 1;
    int walk_counter = 0;
    bool attacking = false;
    int attack_timer = 0;
    int attack_dir = 0;       // 0 = adelante, 1 = arriba, 2 = abajo
    int attack_id = 0;
    bool dashing = false;
    int dash_timer = 0;
    int dash_cooldown = 0;
    bool dying = false;
    int death_timer = 0;
    int fade_in_timer = 0;
    bool game_complete = false;

    // Batalla final contra Flowery (con el otro personaje como aliado)
    bool in_final = false;
    bn::optional<bn::sprite_ptr> flowery_sprite;
    bn::optional<bn::sprite_ptr> ally_sprite;
    bn::vector<bn::sprite_ptr, orb_count> orb_sprites;
    bn::fixed fb_x = 0;
    bn::fixed fb_air = 0;
    bn::fixed fb_air_v = 0;
    int fb_dir = -1;
    int fb_hp = 0;
    int fb_flash = 0;
    int fb_last_hit = -1;
    int fb_timer = 0;
    int final_end_timer = 0;
    bn::fixed ally_x = 0;
    bool ally_right = true;
    int ally_attack = 0;
    int ally_anim = 0;
    bn::fixed orb_x[orb_count] = {};
    bn::fixed orb_y[orb_count] = {};
    bn::fixed orb_vx[orb_count] = {};
    bn::fixed orb_vy[orb_count] = {};
    bool orb_alive[orb_count] = {};
    int rng = 12345;
    int music_timer = 0;
    bn::optional<bn::sound_handle> music_handle;

    for(int i = 0; i < orb_count; ++i)
    {
        orb_sprites.push_back(bn::sprite_items::orb.create_sprite(0, 0));
        orb_sprites[i].set_visible(false);
    }

    // Jefe
    bool boss_active = false;
    bn::fixed boss_x = 0;
    int boss_dir = -1;
    int boss_hp = 0;
    int boss_flash = 0;
    int boss_last_hit_id = -1;
    int boss_timer = 0;
    int boss_charge = 0;
    int boss_float = 0;

    auto set_hero_frame = [&](int hero_frame)
    {
        if(knight)
        {
            hero.set_tiles(bn::sprite_items::knight.tiles_item(), hero_frame);
        }
        else
        {
            hero.set_tiles(bn::sprite_items::hero.tiles_item(), hero_frame);
        }
    };

    auto refresh_masks = [&]()
    {
        for(int i = 0; i < max_lives; ++i)
        {
            masks[i].set_tiles(bn::sprite_items::life.tiles_item(), i < lives ? 0 : 1);
        }
    };

    auto refresh_silk = [&]()
    {
        for(int i = 0; i < max_silk; ++i)
        {
            silk_pips[i].set_tiles(bn::sprite_items::silk.tiles_item(), i < silk ? 1 : 0);
        }
    };

    auto refresh_boss_pips = [&]()
    {
        for(int i = 0; i < boss_pips.size(); ++i)
        {
            boss_pips[i].set_tiles(bn::sprite_items::silk.tiles_item(), i < boss_hp ? 1 : 0);
        }
    };

    auto spawn_spark = [&](bn::fixed world_x, bn::fixed world_y)
    {
        for(int i = 0; i < 4; ++i)
        {
            if(spark_timer[i] == 0)
            {
                spark_timer[i] = 12;
                spark_x[i] = world_x;
                spark_y[i] = world_y;
                sparks[i].set_visible(true);
                break;
            }
        }
    };

    auto start_death = [&]()
    {
        if(knight)
        {
            bn::sound_items::knight_death.play();
            bn::sound_items::knight_death_extra.play();
        }
        else
        {
            bn::sound_items::death.play();
        }
        lives = 0;
        refresh_masks();
        dying = true;
        death_timer = 0;
        vy = -4;
        attacking = false;
    };

    // Carga una sala. arrival: 0 = inicio, 1 = entra por la izquierda, 2 = entra por la derecha, 3 = cae desde arriba
    auto load_room = [&](int index, int arrival)
    {
        room_index = index;
        bg.reset();  // libera la VRAM del fondo anterior antes de cargar el nuevo
        enemies.clear();
        boss_sprite.reset();
        boss_pips.clear();
        lever_sprite.reset();
        door_sprite.reset();
        boss_active = false;

        const rooms::room_data& room = rooms::zone_rooms[zone][index];
        const rooms::zone_extra& extra = rooms::zone_extras[zone];
        bg = rooms::zone_bg_tables[zone][index]->create_bg(0, 0);

        for(int i = 0; i < room.enemy_count && i < enemy_count; ++i)
        {
            enemies.emplace_back(room.enemies[i]);
        }

        // Sala del jefe: aparece el jefe, o la palanca si ya fue vencido
        if(index == arena_room)
        {
            if(! boss_defeated[zone])
            {
                boss_active = true;
                boss_hp = boss_max_hp;
                boss_flash = 0;
                boss_last_hit_id = -1;
                boss_timer = 0;
                boss_charge = 0;
                boss_dir = -1;
                boss_x = extra.boss_max_x - 10;
                boss_sprite = bn::sprite_items::boss.create_sprite(boss_x, extra.boss_top - 46);

                for(int i = 0; i < boss_max_hp; ++i)
                {
                    boss_pips.push_back(bn::sprite_items::silk.create_sprite(-54 + i * 9, 70));
                }

                refresh_boss_pips();
            }
            else if(lever_state[zone] == 1)
            {
                lever_sprite = bn::sprite_items::lever.create_sprite(lever_x[zone], extra.boss_top - 8);
            }
        }
        else if(index == puzzle_room)
        {
            door_sprite = bn::sprite_items::door.create_sprite(extra.door_x, extra.door_top - 16);
            door_sprite->set_tiles(bn::sprite_items::door.tiles_item(), door_open[zone] ? 1 : 0);
        }

        // Hornet aparece sobre la plataforma más cercana a la entrada
        int edge = arrival == 1 ? -106 : (arrival == 2 ? 106 : (arrival == 3 ? 0 : -100));
        int best = -1;
        int best_d = 100000;

        for(int i = 0; i < room.platform_count; ++i)
        {
            const rooms::platform_data& p = room.platforms[i];
            int d;

            if(arrival == 3)
            {
                d = p.top + bn::abs(edge - (p.x1 + p.x2) / 2) / 4;   // la más alta y centrada
            }
            else
            {
                d = edge < p.x1 ? p.x1 - edge : (edge > p.x2 ? edge - p.x2 : 0);
            }

            if(d < best_d)
            {
                best_d = d;
                best = i;
            }
        }

        if(best >= 0)
        {
            const rooms::platform_data& p = room.platforms[best];
            x = bn::clamp(edge, p.x1 + 6, bn::max(p.x1 + 6, p.x2 - 6));
            feet_y = arrival == 3 ? -70 : p.top;
        }
        else
        {
            x = 0;
            feet_y = 40;
        }

        vy = 0;
        on_ground = arrival != 3;
        jumps_left = 1;
        dashing = false;
        attacking = false;
        invulnerable = bn::max(invulnerable, 45);
    };

    auto refresh_final_pips = [&]()
    {
        int lit = (fb_hp * boss_max_hp + final_boss_hp - 1) / final_boss_hp;

        for(int i = 0; i < boss_pips.size(); ++i)
        {
            boss_pips[i].set_tiles(bn::sprite_items::silk.tiles_item(), i < lit ? 1 : 0);
        }
    };

    auto spawn_orb = [&](bn::fixed ox, bn::fixed oy, bn::fixed vx, bn::fixed vy_orb)
    {
        for(int i = 0; i < orb_count; ++i)
        {
            if(! orb_alive[i])
            {
                orb_alive[i] = true;
                orb_x[i] = ox;
                orb_y[i] = oy;
                orb_vx[i] = vx;
                orb_vy[i] = vy_orb;
                orb_sprites[i].set_visible(true);
                break;
            }
        }
    };

    // Empieza (o reinicia) la batalla final: el otro personaje te acompaña como aliado
    auto start_final = [&]()
    {
        if(music_handle)
        {
            music_handle->stop();
            music_handle.reset();
        }

        in_final = true;
        bg.reset();
        enemies.clear();
        boss_sprite.reset();
        boss_pips.clear();
        lever_sprite.reset();
        door_sprite.reset();
        boss_active = false;
        bg = bn::regular_bg_items::battle.create_bg(0, 0);

        fb_hp = final_boss_hp;
        fb_x = 90;
        fb_dir = -1;
        fb_air = 0;
        fb_air_v = 0;
        fb_flash = 0;
        fb_last_hit = -1;
        fb_timer = 0;
        final_end_timer = 0;
        flowery_sprite = bn::sprite_items::flowery.create_sprite(fb_x, final_floor - 32);

        for(int i = 0; i < boss_max_hp; ++i)
        {
            boss_pips.push_back(bn::sprite_items::silk.create_sprite(-54 + i * 9, 70));
        }

        refresh_final_pips();

        for(int i = 0; i < orb_count; ++i)
        {
            orb_alive[i] = false;
            orb_sprites[i].set_visible(false);
        }

        ally_x = -110;
        ally_attack = 0;

        if(knight)
        {
            ally_sprite = bn::sprite_items::hero.create_sprite(ally_x, final_floor - feet_offset);
        }
        else
        {
            ally_sprite = bn::sprite_items::knight.create_sprite(ally_x, final_floor - feet_offset);
        }

        lives = max_lives;
        refresh_masks();
        x = -80;
        feet_y = final_floor;
        vy = 0;
        on_ground = true;
        jumps_left = 1;
        dashing = false;
        attacking = false;
        invulnerable = 60;
        music_timer = 0;
    };

    auto restart_game = [&]()
    {
        lives = max_lives;
        silk = 0;
        dash_cooldown = 0;

        if(in_final)
        {
            start_final();
        }
        else
        {
            load_room(0, 0);
        }

        invulnerable = 60;
        refresh_masks();
        refresh_silk();
        lever_hud.set_visible(lever_state[zone] == 2);
    };

    load_room(0, 0);
    refresh_masks();
    refresh_silk();

    while(true)
    {
        // Secuencia de muerte: Hornet cae parpadeando, la pantalla se funde a negro
        // y reaparece al inicio de la zona con todas sus máscaras
        if(dying)
        {
            ++death_timer;
            vy += gravity;
            feet_y += vy;
            set_hero_frame(frame_jump_down);
            hero.set_visible((death_timer / 3) % 2 == 0);
            slash_fx.set_visible(false);

            if(death_timer > 50)
            {
                set_screen_fade(bn::min(bn::fixed(1), bn::fixed(death_timer - 50) / 40));
            }

            if(death_timer >= 100)
            {
                dying = false;
                restart_game();
                hero.set_visible(true);
                fade_in_timer = 30;
                set_screen_fade(1);
            }

            hero.set_position(x, feet_y - feet_offset);
            bn::core::update();
            continue;
        }

        // Fin del juego: créditos y vuelta a empezar con START
        if(game_complete)
        {
            game_complete = false;
            bg.reset();
            enemies.clear();
            boss_sprite.reset();
            boss_pips.clear();
            lever_sprite.reset();
            door_sprite.reset();
            if(music_handle)
            {
                music_handle->stop();
                music_handle.reset();
            }

            in_final = false;
            flowery_sprite.reset();
            ally_sprite.reset();
            boss_pips.clear();

            for(int i = 0; i < orb_count; ++i)
            {
                orb_alive[i] = false;
                orb_sprites[i].set_visible(false);
            }

            hero.set_visible(false);
            slash_fx.set_visible(false);
            bg = bn::regular_bg_items::credits.create_bg(0, 0);

            while(! bn::keypad::start_pressed())
            {
                bn::core::update();
            }

            hero.set_visible(true);
            zone = 0;

            for(int i = 0; i < rooms::zone_count; ++i)
            {
                boss_defeated[i] = false;
                door_open[i] = false;
                lever_state[i] = 0;
            }

            restart_game();
            continue;
        }

        // Pausa con START
        if(bn::keypad::start_pressed())
        {
            pause_sprite.set_visible(true);

            do
            {
                bn::core::update();
            }
            while(! bn::keypad::start_pressed());

            pause_sprite.set_visible(false);
        }

        // Fundido de entrada tras reaparecer
        if(fade_in_timer > 0)
        {
            --fade_in_timer;
            set_screen_fade(bn::fixed(fade_in_timer) / 30);
        }

        const rooms::zone_extra& extra = rooms::zone_extras[zone];
        const rooms::platform_data* platforms = rooms::zone_rooms[zone][room_index].platforms;
        int platform_total = rooms::zone_rooms[zone][room_index].platform_count;

        if(in_final)
        {
            platforms = rooms::final_platforms;
            platform_total = rooms::final_platform_count;
        }

        // Dash (botón L)
        if(dash_cooldown > 0)
        {
            --dash_cooldown;
        }

        if(bn::keypad::l_pressed() && ! dashing && dash_cooldown == 0)
        {
            dashing = true;
            dash_timer = 0;
            dash_cooldown = dash_cooldown_frames;
            vy = 0;

            if(knight)
            {
                bn::sound_items::knight_dash.play();
            }
        }

        // Movimiento horizontal
        bool moving = false;

        if(dashing)
        {
            x += facing_right ? dash_speed : -dash_speed;
            ++dash_timer;

            if(dash_timer >= dash_frames)
            {
                dashing = false;
            }
        }
        else if(bn::keypad::left_held())
        {
            x -= move_speed;
            hero.set_horizontal_flip(knight);
            facing_right = false;
            moving = true;
        }
        else if(bn::keypad::right_held())
        {
            x += move_speed;
            hero.set_horizontal_flip(! knight);
            facing_right = true;
            moving = true;
        }

        x = bn::clamp(x, bn::fixed(-edge_limit), bn::fixed(edge_limit));

        // Salidas de la sala por el borde izquierdo o derecho (cada sala lleva a otra distinta)
        if(! in_final && (x <= -exit_x || x >= exit_x))
        {
            bool going_left = x < 0;
            int target = going_left ? rooms::zone_rooms[zone][room_index].left : rooms::zone_rooms[zone][room_index].right;
            bool locked = room_index == arena_room && ! boss_defeated[zone];   // no se puede huir del jefe

            if(target == -2 && door_open[zone] && ! going_left)
            {
                // La puerta está abierta: siguiente zona (o final del juego)
                if(zone + 1 < rooms::zone_count)
                {
                    ++zone;
                    load_room(0, 0);
                    platforms = rooms::zone_rooms[zone][room_index].platforms;
                    platform_total = rooms::zone_rooms[zone][room_index].platform_count;
                    lever_hud.set_visible(false);
                }
                else
                {
                    start_final();
                    platforms = rooms::final_platforms;
                    platform_total = rooms::final_platform_count;
                }
            }
            else if(target >= 0 && ! locked)
            {
                load_room(target, going_left ? 2 : 1);
                platforms = rooms::zone_rooms[zone][room_index].platforms;
                platform_total = rooms::zone_rooms[zone][room_index].platform_count;
            }
            else
            {
                x = going_left ? bn::fixed(-exit_x + 1) : bn::fixed(exit_x - 1);
            }
        }

        // Salto y doble salto (botón B)
        if(bn::keypad::b_pressed() && ! dashing)
        {
            if(on_ground)
            {
                vy = jump_speed;
                on_ground = false;
                jumps_left = 1;
                bn::sound_items::jump.play();
            }
            else if(jumps_left > 0)
            {
                vy = jump_speed;
                --jumps_left;
                bn::sound_items::jump.play();
            }
        }

        // Ataque (botón A): con arriba golpea arriba; con abajo en el aire, abajo
        if(bn::keypad::a_pressed() && ! attacking)
        {
            attacking = true;
            attack_timer = 0;
            ++attack_id;

            if(bn::keypad::up_held())
            {
                attack_dir = 1;
            }
            else if(bn::keypad::down_held() && ! on_ground)
            {
                attack_dir = 2;
            }
            else
            {
                attack_dir = 0;
            }

            bn::sound_items::slash.play();
        }

        // Curar (botón R): gasta 3 de seda y recupera una máscara
        if(bn::keypad::r_pressed() && silk >= silk_to_heal && lives < max_lives)
        {
            silk -= silk_to_heal;
            ++lives;
            invulnerable = 30;
            refresh_masks();
            refresh_silk();
        }

        // Gravedad y colisiones (solo se aterriza cayendo); durante el dash no hay gravedad
        bn::fixed previous_feet_y = feet_y;

        if(dashing)
        {
            vy = 0;
        }
        else
        {
            vy += gravity;
            feet_y += vy;
            on_ground = false;

            if(vy >= 0)
            {
                int best_top = 100000;

                for(int i = 0; i < platform_total; ++i)
                {
                    const rooms::platform_data& p = platforms[i];

                    if(x >= p.x1 && x <= p.x2 && previous_feet_y <= p.top && feet_y >= p.top)
                    {
                        best_top = bn::min(best_top, p.top);
                    }
                }

                if(best_top != 100000)
                {
                    feet_y = best_top;
                    vy = 0;
                    on_ground = true;
                    jumps_left = 1;
                }
            }
        }

        // Caer por debajo de la pantalla: en la sala del puzzle mueres; en las demás apareces en otra sala
        if(feet_y > fall_y && ! dying && ! in_final)
        {
            if(room_index == puzzle_room)
            {
                start_death();
            }
            else
            {
                load_room(rooms::zone_rooms[zone][room_index].down, 3);
            }
        }

        // Enemigos: los terrestres patrullan; los voladores persiguen si Hornet se acerca
        for(enemy& e : enemies)
        {
            if(! e.alive)
            {
                continue;
            }

            ++e.anim;

            if(e.flash > 0)
            {
                --e.flash;
            }

            if(e.knock != 0)
            {
                e.x += e.knock;
                e.knock *= bn::fixed(0.8);

                if(bn::abs(e.knock) < bn::fixed(0.2))
                {
                    e.knock = 0;
                }
            }

            if(e.flying)
            {
                bn::fixed dx = x - e.x;
                bn::fixed dy = (feet_y - 14) - e.y;

                if(bn::abs(dx) < 90 && bn::abs(dy) < 70)
                {
                    e.x += dx > 0 ? flyer_speed_x : -flyer_speed_x;
                    e.y += dy > 0 ? flyer_speed_y : -flyer_speed_y;
                    e.dir = dx > 0 ? 1 : -1;
                }
                else
                {
                    e.x += e.dir * flyer_speed_x / 2;

                    if(e.x <= e.min_x)
                    {
                        e.dir = 1;
                    }
                    else if(e.x >= e.max_x)
                    {
                        e.dir = -1;
                    }

                    int phase = e.anim % 64;
                    int triangle = phase < 32 ? phase : 64 - phase;
                    bn::fixed target_y = e.home_y + (triangle / 4 - 4);

                    if(bn::abs(target_y - e.y) > 1)
                    {
                        e.y += target_y > e.y ? flyer_speed_y : -flyer_speed_y;
                    }
                }

                e.y = bn::min(e.y, bn::fixed(70));
                e.sprite.set_tiles(bn::sprite_items::flyer.tiles_item(), (e.anim / 6) % 2);
            }
            else
            {
                bn::fixed speed = enemy_speed;

                if(e.kind == kind_beetle)
                {
                    speed = bn::fixed(0.25);
                }
                else if(e.kind == kind_hopper)
                {
                    speed = e.hop > 0 ? bn::fixed(1) : bn::fixed(0.5);

                    // el saltarín da un brinco de vez en cuando
                    if(e.hop > 0 || e.hop_v > 0)
                    {
                        e.hop += e.hop_v;
                        e.hop_v -= bn::fixed(0.2);

                        if(e.hop <= 0)
                        {
                            e.hop = 0;
                            e.hop_v = 0;
                        }
                    }
                    else if(e.anim % 100 == 60)
                    {
                        e.hop_v = 3;
                        e.hop = bn::fixed(0.1);
                    }
                }

                e.x += speed * e.dir;

                if(e.x <= e.min_x)
                {
                    e.x = e.min_x;
                    e.dir = 1;
                }
                else if(e.x >= e.max_x)
                {
                    e.x = e.max_x;
                    e.dir = -1;
                }

                if(e.kind == kind_beetle)
                {
                    e.sprite.set_tiles(bn::sprite_items::beetle.tiles_item(), (e.anim / 12) % 4);
                }
                else if(e.kind == kind_hopper)
                {
                    int hopper_frame = e.hop > 0 ? (e.hop_v > 0 ? 3 : 4) : (e.anim / 10) % 3;
                    e.sprite.set_tiles(bn::sprite_items::hopper.tiles_item(), hopper_frame);
                }
                else
                {
                    e.sprite.set_tiles(bn::sprite_items::enemy.tiles_item(), (e.anim / 8) % 4);
                }
            }

            e.x = bn::clamp(e.x, bn::fixed(-edge_limit), bn::fixed(edge_limit));
            e.sprite.set_horizontal_flip(e.dir < 0);
            e.sprite.set_visible(e.flash == 0 || (e.flash / 2) % 2 == 0);
        }

        // Jefe: patrulla la sala y de vez en cuando embiste hacia Hornet
        if(boss_active)
        {
            ++boss_timer;

            if(boss_flash > 0)
            {
                --boss_flash;
            }

            if(boss_charge == 0 && boss_timer % 180 == 120)
            {
                boss_charge = 40;
                boss_dir = x > boss_x ? 1 : -1;
            }

            bn::fixed boss_speed = boss_walk_speed;

            if(boss_charge > 0)
            {
                --boss_charge;
                boss_speed = boss_charge_speed;
            }

            boss_x += boss_speed * boss_dir;

            if(boss_x <= extra.boss_min_x)
            {
                boss_x = extra.boss_min_x;
                boss_dir = 1;
            }
            else if(boss_x >= extra.boss_max_x)
            {
                boss_x = extra.boss_max_x;
                boss_dir = -1;
            }

            // el sprite del jefe mira hacia la derecha; se voltea al ir a la izquierda
            int boss_phase = boss_timer % 48;
            boss_float = (boss_phase < 24 ? boss_phase : 48 - boss_phase) / 6;

            if(boss_flash > 0)
            {
                boss_sprite->set_tiles(bn::sprite_items::boss.tiles_item(), 8);
            }
            else if(boss_charge > 0)
            {
                boss_sprite->set_tiles(bn::sprite_items::boss.tiles_item(), 4 + (boss_timer / 4) % 4);
            }
            else
            {
                boss_sprite->set_tiles(bn::sprite_items::boss.tiles_item(), (boss_timer / 10) % 4);
            }

            boss_sprite->set_horizontal_flip(boss_dir < 0);
            boss_sprite->set_visible(true);
        }

        // Batalla final contra Flowery
        if(in_final)
        {
            ++fb_timer;

            // música: el tramo del video se repite cada 60 segundos
            if(music_timer > 0)
            {
                --music_timer;
            }
            else
            {
                music_handle = bn::sound_items::battle_music.play();
                music_timer = 3600;
            }

            if(fb_flash > 0)
            {
                --fb_flash;
            }

            if(fb_hp > 0)
            {
                int phase = fb_hp > 20 ? 1 : (fb_hp > 10 ? 2 : 3);
                bn::fixed boss_move = phase == 1 ? bn::fixed(0.6) : (phase == 2 ? bn::fixed(0.9) : bn::fixed(1.3));

                fb_x += boss_move * fb_dir;

                if(fb_x <= -100)
                {
                    fb_x = -100;
                    fb_dir = 1;
                }
                else if(fb_x >= 100)
                {
                    fb_x = 100;
                    fb_dir = -1;
                }

                // salto (fases 2 y 3)
                if(fb_air > 0 || fb_air_v > 0)
                {
                    fb_air += fb_air_v;
                    fb_air_v -= bn::fixed(0.25);

                    if(fb_air <= 0)
                    {
                        fb_air = 0;
                        fb_air_v = 0;
                    }
                }
                else if(phase >= 2 && fb_timer % 150 == 90)
                {
                    fb_air_v = 4;
                    fb_air = bn::fixed(0.1);
                }

                // círculos de colores dirigidos hacia el jugador
                int period = phase == 1 ? 130 : (phase == 2 ? 100 : 70);

                if(fb_timer % period == 0)
                {
                    bn::fixed aim_x = x - fb_x;
                    bn::fixed aim_y = (feet_y - 14) - (final_floor - 30 - fb_air);
                    spawn_orb(fb_x, final_floor - 30 - fb_air,
                              bn::clamp(aim_x / 50, bn::fixed(-1.8), bn::fixed(1.8)),
                              bn::clamp(aim_y / 50, bn::fixed(-1.2), bn::fixed(1.2)));
                }

                // fase 3: lluvia de círculos desde arriba
                if(phase == 3 && fb_timer % 45 == 0)
                {
                    rng = (rng * 75 + 74) % 65537;
                    spawn_orb(-100 + rng % 200, -80, 0, bn::fixed(1.2));
                }
            }

            for(int i = 0; i < orb_count; ++i)
            {
                if(orb_alive[i])
                {
                    orb_x[i] += orb_vx[i];
                    orb_y[i] += orb_vy[i];

                    if(orb_x[i] < -130 || orb_x[i] > 130 || orb_y[i] > final_floor || orb_y[i] < -100)
                    {
                        orb_alive[i] = false;
                        orb_sprites[i].set_visible(false);
                    }
                    else
                    {
                        orb_sprites[i].set_tiles(bn::sprite_items::orb.tiles_item(), i % 4);
                        orb_sprites[i].set_position(orb_x[i], orb_y[i]);
                    }
                }
            }

            // el otro personaje te acompaña y ataca al jefe cuando está cerca
            if(ally_sprite)
            {
                bn::fixed ally_target = x + (facing_right ? -30 : 30);
                bn::fixed ally_gap = ally_target - ally_x;
                bool ally_moving = bn::abs(ally_gap) > 3;
                ++ally_anim;

                if(ally_moving)
                {
                    ally_x += ally_gap > 0 ? bn::fixed(1.2) : bn::fixed(-1.2);
                    ally_right = ally_gap > 0;
                }

                if(ally_attack == 0 && fb_hp > 0 && bn::abs(ally_x - fb_x) < 60 && fb_timer % 80 == 0)
                {
                    ally_attack = 16;
                    ally_right = fb_x > ally_x;
                }

                if(ally_attack > 0)
                {
                    --ally_attack;

                    if(ally_attack == 8 && fb_hp > 0)
                    {
                        --fb_hp;
                        fb_flash = 10;
                        spawn_spark(fb_x, final_floor - 30);
                        refresh_final_pips();
                    }
                }

                int ally_frame = frame_idle;

                if(ally_attack > 0)
                {
                    ally_frame = frame_attack_first + (16 - ally_attack) / 4;
                }
                else if(ally_moving)
                {
                    ally_frame = frame_walk_first + (ally_anim / 6) % walk_frames;
                }

                if(knight)
                {
                    ally_sprite->set_tiles(bn::sprite_items::hero.tiles_item(), ally_frame);
                }
                else
                {
                    ally_sprite->set_tiles(bn::sprite_items::knight.tiles_item(), ally_frame);
                }

                // la hoja de Hornet mira a la izquierda y la del Caballero a la derecha
                ally_sprite->set_horizontal_flip(knight ? ally_right : ! ally_right);
                ally_sprite->set_position(ally_x, final_floor - feet_offset);
            }

            if(flowery_sprite)
            {
                flowery_sprite->set_tiles(bn::sprite_items::flowery.tiles_item(), (fb_timer / 14) % 2);
                flowery_sprite->set_horizontal_flip(fb_dir < 0);
                flowery_sprite->set_visible(fb_flash == 0 || (fb_flash / 2) % 2 == 0);
                flowery_sprite->set_position(fb_x, final_floor - 32 - fb_air);
            }

            // Flowery cae derrotado: los círculos desaparecen y llegan los créditos
            if(fb_hp <= 0 && flowery_sprite)
            {
                flowery_sprite.reset();
                boss_pips.clear();
                bn::sound_items::slash.play();
                final_end_timer = 150;

                for(int i = 0; i < orb_count; ++i)
                {
                    orb_alive[i] = false;
                    orb_sprites[i].set_visible(false);
                }
            }

            if(final_end_timer > 0)
            {
                --final_end_timer;

                if(final_end_timer == 0)
                {
                    game_complete = true;
                }
            }
        }

        // Ataque de Hornet: golpea a los enemigos y al jefe en la zona del golpe (una vez por ataque)
        if(attacking)
        {
            bn::fixed ax1;
            bn::fixed ax2;
            bn::fixed ay1;
            bn::fixed ay2;

            if(attack_dir == 1)
            {
                ax1 = x - 20;
                ax2 = x + 20;
                ay1 = feet_y - 72;
                ay2 = feet_y - 26;
            }
            else if(attack_dir == 2)
            {
                ax1 = x - 18;
                ax2 = x + 18;
                ay1 = feet_y - 8;
                ay2 = feet_y + 34;
            }
            else
            {
                ax1 = facing_right ? x : x - 44;
                ax2 = facing_right ? x + 44 : x;
                ay1 = feet_y - 32;
                ay2 = feet_y + 2;
            }

            for(enemy& e : enemies)
            {
                if(! e.alive || e.last_hit_id == attack_id)
                {
                    continue;
                }

                bn::fixed ey1 = e.flying ? e.y - 8 : e.y - e.hop - 20;
                bn::fixed ey2 = e.flying ? e.y + 8 : e.y - e.hop;
                bn::fixed ex = e.flying ? 8 : 12;

                if(overlaps(ax1, ax2, ay1, ay2, e.x - ex, e.x + ex, ey1, ey2))
                {
                    e.last_hit_id = attack_id;
                    --e.hp;
                    e.flash = 10;
                    e.knock = e.x > x ? bn::fixed(3) : bn::fixed(-3);
                    spawn_spark(e.x, e.flying ? e.y : e.y - 10);

                    if(silk < max_silk)
                    {
                        ++silk;
                        refresh_silk();
                    }

                    if(attack_dir == 2)
                    {
                        vy = pogo_speed;     // rebote al golpear hacia abajo
                        jumps_left = 1;
                    }

                    if(e.hp <= 0)
                    {
                        e.alive = false;
                        e.sprite.set_visible(false);
                    }
                }
            }

            if(in_final && fb_hp > 0 && fb_last_hit != attack_id &&
               overlaps(ax1, ax2, ay1, ay2, fb_x - 14, fb_x + 14, bn::fixed(final_floor - 62) - fb_air, bn::fixed(final_floor) - fb_air))
            {
                fb_last_hit = attack_id;
                --fb_hp;
                fb_flash = 10;
                spawn_spark(fb_x, final_floor - 30 - fb_air);
                refresh_final_pips();

                if(silk < max_silk)
                {
                    ++silk;
                    refresh_silk();
                }

                if(attack_dir == 2)
                {
                    vy = pogo_speed;
                    jumps_left = 1;
                }
            }

            if(boss_active && boss_last_hit_id != attack_id &&
               overlaps(ax1, ax2, ay1, ay2, boss_x - 26, boss_x + 26, bn::fixed(extra.boss_top - 76), bn::fixed(extra.boss_top - 10)))
            {
                boss_last_hit_id = attack_id;
                --boss_hp;
                boss_flash = 10;
                spawn_spark(boss_x, extra.boss_top - 44);
                refresh_boss_pips();

                if(silk < max_silk)
                {
                    ++silk;
                    refresh_silk();
                }

                if(attack_dir == 2)
                {
                    vy = pogo_speed;
                    jumps_left = 1;
                }

                if(boss_hp <= 0)
                {
                    // El jefe cae y suelta la palanca
                    boss_active = false;
                    boss_defeated[zone] = true;
                    boss_sprite.reset();
                    boss_pips.clear();
                    lever_state[zone] = 1;
                    lever_x[zone] = boss_x.integer();
                    lever_sprite = bn::sprite_items::lever.create_sprite(lever_x[zone], extra.boss_top - 8);
                    bn::sound_items::slash.play();
                }
            }
        }

        // Palanca: se recoge al tocarla
        if(lever_sprite && lever_state[zone] == 1 &&
           overlaps(x - 8, x + 8, feet_y - 28, feet_y, lever_x[zone] - 10, lever_x[zone] + 10, bn::fixed(extra.boss_top - 18), bn::fixed(extra.boss_top)))
        {
            lever_state[zone] = 2;
            lever_sprite.reset();
            lever_hud.set_visible(true);
            bn::sound_items::jump.play();
        }

        // Puerta: con la palanca, pulsa arriba junto a ella para abrirla
        if(door_sprite && room_index == puzzle_room && ! door_open[zone] && lever_state[zone] == 2 &&
           bn::abs(x - extra.door_x) < 20 && bn::abs(feet_y - extra.door_top) < 8 && bn::keypad::up_pressed())
        {
            door_open[zone] = true;
            lever_state[zone] = 3;
            lever_hud.set_visible(false);
            door_sprite->set_tiles(bn::sprite_items::door.tiles_item(), 1);
            bn::sound_items::slash.play();
        }

        // Daño: tocar a un enemigo o al jefe quita una máscara (el dash da invulnerabilidad)
        if(invulnerable > 0)
        {
            --invulnerable;
        }
        else if(! dashing)
        {
            bool hit = false;
            bn::fixed hit_x = 0;

            for(enemy& e : enemies)
            {
                if(! e.alive)
                {
                    continue;
                }

                bn::fixed ey1 = e.flying ? e.y - 7 : e.y - e.hop - 20;
                bn::fixed ey2 = e.flying ? e.y + 7 : e.y - e.hop;
                bn::fixed ex = e.flying ? 7 : 11;

                if(overlaps(x - 8, x + 8, feet_y - 28, feet_y, e.x - ex, e.x + ex, ey1, ey2))
                {
                    hit = true;
                    hit_x = e.x;
                    break;
                }
            }

            if(! hit && in_final)
            {
                if(fb_hp > 0 && overlaps(x - 8, x + 8, feet_y - 28, feet_y, fb_x - 12, fb_x + 12,
                                         bn::fixed(final_floor - 60) - fb_air, bn::fixed(final_floor) - fb_air))
                {
                    hit = true;
                    hit_x = fb_x;
                }

                for(int i = 0; i < orb_count && ! hit; ++i)
                {
                    if(orb_alive[i] && overlaps(x - 8, x + 8, feet_y - 28, feet_y,
                                                orb_x[i] - 5, orb_x[i] + 5, orb_y[i] - 5, orb_y[i] + 5))
                    {
                        hit = true;
                        hit_x = orb_x[i];
                        orb_alive[i] = false;
                        orb_sprites[i].set_visible(false);
                    }
                }
            }

            if(! hit && boss_active &&
               overlaps(x - 8, x + 8, feet_y - 28, feet_y, boss_x - 22, boss_x + 22, bn::fixed(extra.boss_top - 70), bn::fixed(extra.boss_top - 14)))
            {
                hit = true;
                hit_x = boss_x;
            }

            if(hit)
            {
                --lives;
                invulnerable = invulnerable_frames;
                vy = -3;
                on_ground = false;
                x += x < hit_x ? -20 : 20;
                x = bn::clamp(x, bn::fixed(-edge_limit), bn::fixed(edge_limit));
                refresh_masks();

                if(knight)
                {
                    bn::sound_items::knight_damage.play();
                }

                if(lives <= 0)
                {
                    start_death();
                }
            }
        }

        // Animación de Hornet
        int frame = frame_idle;

        if(dashing)
        {
            frame = frame_dash_first + (dash_timer / 3) % 4;
        }
        else if(attacking)
        {
            frame = frame_attack_first + attack_timer / attack_wait;
        }
        else if(! on_ground)
        {
            if(vy < -1)
            {
                frame = frame_jump_up;
            }
            else if(vy <= 1)
            {
                frame = frame_jump_mid;
            }
            else
            {
                frame = frame_jump_down;
            }

            walk_counter = 0;
        }
        else if(moving)
        {
            frame = frame_walk_first + (walk_counter / walk_wait) % walk_frames;
            ++walk_counter;
        }
        else
        {
            walk_counter = 0;
        }

        if(attacking)
        {
            ++attack_timer;

            if(attack_timer >= attack_frames * attack_wait)
            {
                attacking = false;
            }
        }

        set_hero_frame(frame);
        hero.set_visible(invulnerable == 0 || (invulnerable / 4) % 2 == 0);

        // Posiciones en pantalla (cada sala es una sola pantalla, sin cámara)
        hero.set_position(x, feet_y - feet_offset);

        if(boss_sprite)
        {
            boss_sprite->set_position(boss_x, extra.boss_top - 46 - boss_float);
        }

        // Arco del golpe
        if(attacking && (! knight || attack_dir != 0))
        {
            slash_fx.set_visible(true);
            slash_fx.set_tiles(bn::sprite_items::slashfx.tiles_item(), attack_dir);
            slash_fx.set_horizontal_flip(! facing_right);

            if(attack_dir == 1)
            {
                slash_fx.set_position(x, feet_y - 56);
            }
            else if(attack_dir == 2)
            {
                slash_fx.set_position(x, feet_y + 22);
            }
            else
            {
                slash_fx.set_position(x + (facing_right ? 34 : -34), feet_y - 16);
            }
        }
        else
        {
            slash_fx.set_visible(false);
        }

        // Chispas de impacto
        for(int i = 0; i < 4; ++i)
        {
            if(spark_timer[i] > 0)
            {
                --spark_timer[i];
                sparks[i].set_tiles(bn::sprite_items::spark.tiles_item(), spark_timer[i] > 6 ? 0 : 1);
                sparks[i].set_position(spark_x[i], spark_y[i]);

                if(spark_timer[i] == 0)
                {
                    sparks[i].set_visible(false);
                }
            }
        }

        for(enemy& e : enemies)
        {
            if(e.flying)
            {
                e.sprite.set_position(e.x, e.y);
            }
            else
            {
                e.sprite.set_position(e.x, e.y - e.hop - enemy_center_offset);
            }
        }

        bn::core::update();
    }
}
