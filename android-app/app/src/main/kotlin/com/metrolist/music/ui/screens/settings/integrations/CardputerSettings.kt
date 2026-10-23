/**
 * Metrolist Project (C) 2026
 * Licensed under GPL-3.0 | See git history for contributors
 */

package com.metrolist.music.ui.screens.settings.integrations

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ElevatedCard
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.navigation.NavController
import com.metrolist.music.LocalPlayerAwareWindowInsets
import com.metrolist.music.R
import com.metrolist.music.cardputer.CardputerHub
import com.metrolist.music.cardputer.CardputerKeepAliveService
import com.metrolist.music.cardputer.CardputerPairing
import com.metrolist.music.ui.component.IconButton
import com.metrolist.music.ui.utils.backToMain
import kotlinx.coroutines.delay

private enum class PairState { IDLE, WAITING, CONNECTED }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun CardputerSettings(navController: NavController) {
    val context = LocalContext.current

    var code by remember { mutableStateOf("") }
    var secondsLeft by remember { mutableIntStateOf(0) }
    var state by remember { mutableStateOf(PairState.IDLE) }
    var message by remember { mutableStateOf("") }
    var devices by remember { mutableIntStateOf(CardputerPairing.deviceCount(context)) }
    var running by remember { mutableStateOf(CardputerHub.running) }
    var keepAlive by remember { mutableStateOf(CardputerKeepAliveService.isEnabled(context)) }
    var addresses by remember { mutableStateOf(CardputerPairing.localAddresses()) }

    val expiredText = stringResource(R.string.cardputer_code_expired)
    val disconnectedText = stringResource(R.string.cardputer_disconnected)
    val offText = stringResource(R.string.cardputer_server_off)

    // Keep the server status fresh while this screen is open.
    LaunchedEffect(Unit) {
        while (true) {
            running = CardputerHub.running
            addresses = CardputerPairing.localAddresses()
            devices = CardputerPairing.deviceCount(context)
            delay(2000)
        }
    }

    // Count down and watch for the Cardputer claiming the code.
    LaunchedEffect(code, state) {
        if (state != PairState.WAITING) return@LaunchedEffect
        while (secondsLeft > 0 && state == PairState.WAITING) {
            delay(1000)
            secondsLeft--
            if (CardputerPairing.state(code) == "claimed") {
                state = PairState.CONNECTED
                devices = CardputerPairing.deviceCount(context)
                return@LaunchedEffect
            }
        }
        if (state == PairState.WAITING) {
            state = PairState.IDLE
            message = expiredText
        }
    }

    fun generate() {
        message = ""
        if (!CardputerHub.running) {
            message = offText
            return
        }
        val c = CardputerPairing.createCode(context)
        if (c == null) {
            message = "Could not create a unique code, try again."
        } else {
            code = c
            secondsLeft = 600
            state = PairState.WAITING
        }
    }

    Column(
        Modifier
            .windowInsetsPadding(
                LocalPlayerAwareWindowInsets.current.only(WindowInsetsSides.Horizontal + WindowInsetsSides.Bottom)
            )
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 16.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Spacer(
            Modifier.windowInsetsPadding(
                LocalPlayerAwareWindowInsets.current.only(WindowInsetsSides.Top)
            )
        )

        Text(
            text = stringResource(R.string.cardputer_intro),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )

        Text(
            text = if (running) {
                stringResource(
                    R.string.cardputer_server_running,
                    addresses.joinToString(", ").ifEmpty { "-" },
                )
            } else offText,
            style = MaterialTheme.typography.bodySmall,
            color = if (running) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.error,
        )

        Text(
            text = stringResource(R.string.cardputer_devices, devices),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )

        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Column(Modifier.weight(1f)) {
                Text(
                    text = stringResource(R.string.cardputer_keep_alive),
                    style = MaterialTheme.typography.titleMedium,
                )
                Text(
                    text = stringResource(R.string.cardputer_keep_alive_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Switch(
                checked = keepAlive,
                onCheckedChange = {
                    keepAlive = it
                    CardputerKeepAliveService.setEnabled(context, it)
                },
            )
        }

        if (state == PairState.WAITING || state == PairState.CONNECTED) {
            ElevatedCard(
                shape = RoundedCornerShape(24.dp),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(24.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    if (state == PairState.CONNECTED) {
                        Text(
                            text = stringResource(R.string.cardputer_connected),
                            style = MaterialTheme.typography.headlineSmall,
                            fontWeight = FontWeight.Black,
                            color = MaterialTheme.colorScheme.primary,
                            textAlign = TextAlign.Center,
                        )
                    } else {
                        Text(
                            text = code.chunked(4).joinToString("  "),
                            style = MaterialTheme.typography.displayMedium,
                            fontFamily = FontFamily.Monospace,
                            fontWeight = FontWeight.Black,
                            color = MaterialTheme.colorScheme.primary,
                            textAlign = TextAlign.Center,
                        )
                        Text(
                            text = stringResource(R.string.cardputer_code_instructions),
                            style = MaterialTheme.typography.bodyMedium,
                            textAlign = TextAlign.Center,
                        )
                        Text(
                            text = stringResource(
                                R.string.cardputer_expires_in,
                                "%d:%02d".format(secondsLeft / 60, secondsLeft % 60),
                            ),
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
        }

        if (message.isNotEmpty()) {
            Text(
                text = message,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }

        Button(
            onClick = { generate() },
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text(
                stringResource(
                    if (state == PairState.WAITING || state == PairState.CONNECTED) R.string.cardputer_new_code
                    else R.string.cardputer_generate_code
                )
            )
        }

        OutlinedButton(
            onClick = {
                CardputerPairing.resetAll(context)
                devices = 0
                code = ""
                state = PairState.IDLE
                message = disconnectedText
            },
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text(stringResource(R.string.cardputer_disconnect_all))
        }

        Spacer(Modifier.height(32.dp))
    }

    TopAppBar(
        title = { Text(stringResource(R.string.cardputer_connect)) },
        navigationIcon = {
            IconButton(
                onClick = navController::navigateUp,
                onLongClick = navController::backToMain,
            ) {
                Icon(
                    painterResource(R.drawable.arrow_back),
                    contentDescription = null,
                )
            }
        }
    )
}
