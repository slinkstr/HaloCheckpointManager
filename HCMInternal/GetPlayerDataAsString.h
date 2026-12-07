#pragma once
#include "pch.h"
#include "GameState.h"
#include "GetObjectAddress.h"
#include "GetObjectPhysics.h"
#include "GetObjectHealth.h"
#include "GetPlayerDatum.h"
#include "GetPlayerViewAngle.h"
#include "GetBipedsVehicleDatum.h"
#include "SubpixelID.h"
#include "FormatOrWaiting.h"



template <GameState::Value gameT>
class GetPlayerDataAsString
{
public:
	// setup stringstream formatting flags and preallocate some memory
	std::ostringstream ss = (static_cast<std::ostringstream&&>(std::ostringstream{} << std::setprecision(6) << std::fixed << std::showpos << std::string(200, '\0')));
	std::string buildDataString()
	{
		ss.str("");


		ss << "Player Data: " << std::endl;

		lockOrThrow(getObjectAddressWeak, getObjectAddress);
		lockOrThrow(getPlayerDatumWeak, getPlayerDatum);

		LOG_ONCE(PLOG_VERBOSE << "GetPlayerDataAsString::buildDataString");

		Datum playerDatum;
		uintptr_t playerAddress = 0;
		CommonObjectType playerObjectType = CommonObjectType::Biped;
		bool playerReady = false;
		try
		{
			playerDatum = getPlayerDatum->getPlayerDatum();
			if (getObjectAddress->isValidDatum(playerDatum))
			{
				playerAddress = getObjectAddress->getObjectAddress(playerDatum, &playerObjectType);
				playerReady = true;
			}
		}
		catch (const HCMRuntimeException&)
		{
			playerReady = false;
		}

		const bool typeIsBipedOrUnknown = !playerReady || playerObjectType == CommonObjectType::Biped;
		const bool typeIsBipedVehicleOrUnknown = typeIsBipedOrUnknown || playerObjectType == CommonObjectType::Vehicle;

		if (getPlayerViewAngleOptionalWeak.has_value())
		{
			ss << " LookAngle: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
				lockOrThrow(getPlayerViewAngleOptionalWeak.value(), getPlayerViewAngle);
				o << getPlayerViewAngle->getPlayerViewAngle();
			}) << std::endl;
		}

		if (getPlayerViewAngleIDOptionalWeak.has_value())
		{
			ss << " Subpixel ID: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
				lockOrThrow(getPlayerViewAngleIDOptionalWeak.value(), getPlayerViewAngle);
				o << SubpixelID::fromFloat(getPlayerViewAngle->getPlayerViewAngle().x);
			}) << std::endl;
		}

		if (getObjectPhysicsOptionalWeakPos.has_value())
		{
			ss << " Pos: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
				lockOrThrow(getObjectPhysicsOptionalWeakPos.value(), getObjectPhysics);
				o << *getObjectPhysics->getObjectPosition(playerDatum);
			}) << std::endl;
		}

		if (typeIsBipedVehicleOrUnknown && getObjectPhysicsOptionalWeakVel.has_value())
		{
			ss << " Velocity: " << std::endl;
			if (velocityAbsolute)
			{
				ss << "  Abs: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					o << *getObjectPhysics->getObjectVelocity(playerDatum);
				}) << std::endl;
			}

			if (velocityXY)
			{
				ss << "  XY:  " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					const auto* currentVelocity = getObjectPhysics->getObjectVelocity(playerDatum);
					o << std::sqrtf(std::pow(currentVelocity->x, 2) + std::pow(currentVelocity->y, 2));
				}) << std::endl;
			}

			if (velocityXYZ)
			{
				ss << "  XYZ: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					const auto* currentVelocity = getObjectPhysics->getObjectVelocity(playerDatum);
					o << std::sqrtf(std::pow(currentVelocity->x, 2) + std::pow(currentVelocity->y, 2) + std::pow(currentVelocity->z, 2));
				}) << std::endl;
			}
		}

		if (typeIsBipedVehicleOrUnknown && getObjectHealthOptionalWeak.has_value())
		{
			ss << std::noshowpos;

			ss << " Health: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
				lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
				o << getObjectHealth->getObjectHealth(playerAddress, playerObjectType).value;
			}) << std::endl;

			constexpr float gameTickRate = gameT == GameState::Value::Halo1 ? 30.f : 60.f;

			if constexpr (gameT == GameState::Value::HaloReach || gameT == GameState::Value::Halo4)
			{
				if (typeIsBipedOrUnknown && showHealthShieldCooldown)
				{
					ss << "  Cooldown: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
						lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
						const auto healthCooldown = getObjectHealth->getObjectHealthCooldown(playerAddress, playerObjectType);
						o << (healthCooldown == 0 ? 0.f : ((float)healthCooldown / gameTickRate)) << "s";
					}) << std::endl;
				}
			}

			if (typeIsBipedOrUnknown)
			{
				ss << " Shield: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
					lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
					o << getObjectHealth->getObjectShields(playerAddress, playerObjectType).value;
				}) << std::endl;
			}

			if (typeIsBipedOrUnknown && showHealthShieldCooldown)
			{
				ss << "  Cooldown: " << formatOrWaiting(ss, playerReady, [&](std::ostream& o) {
					lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
					const auto shieldCooldown = getObjectHealth->getObjectShieldCooldown(playerAddress, playerObjectType);
					o << (shieldCooldown == 0 ? 0.f : ((float)shieldCooldown / gameTickRate)) << "s";
				}) << std::endl;
			}

			if (getBipedsVehicleDatumOptionalWeak.has_value() && typeIsBipedOrUnknown)
			{
				bool vehicleIsPresent = !playerReady;
				Datum vehicleDatum;
				if (playerReady)
				{
					try
					{
						lockOrThrow(getBipedsVehicleDatumOptionalWeak.value(), getBipedsVehicleDatum);
						vehicleDatum = getBipedsVehicleDatum->getBipedsVehicleDatum(playerAddress);
						vehicleIsPresent = !vehicleDatum.isNull() && getObjectAddress->isValidDatum(vehicleDatum);
					}
					catch (const HCMRuntimeException&)
					{
						vehicleIsPresent = true;
					}
				}

				if (vehicleIsPresent)
				{
					ss << " Vehi Health: " << formatOrWaiting(ss, playerReady && !vehicleDatum.isNull(), [&](std::ostream& o) {
						lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
						o << getObjectHealth->getObjectHealth(vehicleDatum).value;
					}) << std::endl;
				}
			}

			ss << std::showpos;
		}

		return ss.str();
	}

	GetPlayerDataAsString(std::weak_ptr<GetObjectAddress> getObjectAddress, std::weak_ptr<GetPlayerDatum> getPlayerDatum)
		: getObjectAddressWeak(getObjectAddress), getPlayerDatumWeak(getPlayerDatum)
	{

	}


	// necessary injected services
	std::weak_ptr<GetObjectAddress> getObjectAddressWeak;
	std::weak_ptr<GetPlayerDatum> getPlayerDatumWeak;


	// optional injected services
	std::optional<std::weak_ptr<GetObjectPhysics>> getObjectPhysicsOptionalWeakPos; // getObjectPhysics duplicated for control purposes (pos vs vel)
	std::optional<std::weak_ptr<GetObjectPhysics>> getObjectPhysicsOptionalWeakVel;
	std::optional<std::weak_ptr<GetPlayerViewAngle>> getPlayerViewAngleOptionalWeak;
	std::optional<std::weak_ptr<GetPlayerViewAngle>> getPlayerViewAngleIDOptionalWeak;
	std::optional<std::weak_ptr<GetObjectHealth>> getObjectHealthOptionalWeak; 
	std::optional < std::weak_ptr<GetBipedsVehicleDatum>> getBipedsVehicleDatumOptionalWeak;

	bool velocityAbsolute;
	bool velocityXY;
	bool velocityXYZ;
	bool showHealthShieldCooldown;


};
